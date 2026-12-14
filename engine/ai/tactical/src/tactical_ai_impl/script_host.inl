// TacticalAiWorld::Impl member declarations. Included inside the class in tactical_ai_impl.hpp.
    // ================= lua::AiScriptHost (A2 family) =================
    bool tf_valid(int32_t tf) override { return tf_rec(tf) != nullptr; }
    int32_t tf_force_count(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        if (!t) return 0;
        prune_tf(*t);
        return static_cast<int32_t>(t->units.size());
    }
    void tf_set_flag(int32_t tf, lua::AiTfFlag flag, bool value) override;
    int32_t tf_produce_force(int32_t tf, const lua::AiArg&, bool) override {
        TfRec* t = tf_rec(tf);
        if (!t) return -1;
        claim_force(*t);
        return new_status(t->plan, tf, StatusKind::ProduceForce);
    }
    int32_t tf_get_stage(int32_t) override { return -1; }
    bool tf_all_on_free_store(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        return t && t->pending.empty();
    }
    int32_t tf_order(int32_t tf, lua::AiTfOrder order, const lua::AiArg& arg) override {
        TfRec* t = tf_rec(tf);
        if (!t) return -1;
        if (order == lua::AiTfOrder::MoveTo) return tf_tactical_order(tf, lua::AiTacticalOrder::MoveTo, arg, {}, -1.0, false);
        // Form_Units / Activate_Ability: A2's binding drops the ability name [port: no effect]; galactic
        // orders do not exist in tactical.
        if (order == lua::AiTfOrder::FormUnits || order == lua::AiTfOrder::ActivateAbility) return new_status(t->plan, tf, StatusKind::Done);
        return -1;
    }
    bool tf_is_raid_capable(int32_t) override { return false; }
    void tf_release_forces(int32_t tf, double fraction) override {
        TfRec* t = tf_rec(tf);
        if (!t) return;
        const auto n = std::min(static_cast<size_t>(std::floor(fraction * static_cast<double>(t->units.size()) + 1e-9)), t->units.size());
        const std::vector<ObjectHandle> gone(t->units.begin(), t->units.begin() + static_cast<std::ptrdiff_t>(n));
        t->units.erase(t->units.begin(), t->units.begin() + static_cast<std::ptrdiff_t>(n));
        for (const ObjectHandle u : gone) release_to_free_store(t->player, u, pp_of_tf(*t));
        if (n > 0) units_lost(*t);  // Release_Unit path (0x5ff2d0)
    }
    void tf_release_unit(int32_t tf, ObjectHandle unit) override {
        TfRec* t = tf_rec(tf);
        if (!t) return;
        auto& u = t->units;
        const auto it = std::find(u.begin(), u.end(), unit);
        if (it == u.end()) return;
        u.erase(it);
        release_to_free_store(t->player, unit, pp_of_tf(*t));
        units_lost(*t);  // Release_Unit (0x5ff2d0)
    }
    std::vector<ObjectHandle> tf_units(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        if (!t) return {};
        prune_tf(*t);
        return t->units;
    }
    std::string tf_goal_type_name(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        const auto pit = t ? plans.find(t->plan) : plans.end();
        if (pit == plans.end() || pit->second.goal_type >= defs.goals.size()) return {};
        return defs.goals[pit->second.goal_type].name;
    }
    bool tf_collect_free_units(int32_t tf, uint64_t category_mask) override;
    bool status_finished(int32_t status) override {
        const auto it = statuses.find(status);
        if (it == statuses.end()) return true;
        // refixf t06 (AI_TACTICAL §7.4): the space reinforcement places its units inside IsFinished, once per Lua poll.
        if (it->second.kind == StatusKind::SpaceReinforce && !it->second.finished) space_reinforce_poll(it->second);
        // S7 t21 (§7.3.1, IsFinished 0x73a8d0): an unfinished ambush re-plans when Lua polls it more than 150 mode frames
        // after its last plan (new point from the target's current position and facing; every member re-ordered).
        if (it->second.kind == StatusKind::Ambush && !it->second.finished && mode_frame - it->second.plan_frame > 150)
            ambush_plan(it->second, false);
        return it->second.finished;
    }
    lua::AiStatusResult status_result(int32_t status) override {
        const auto it = statuses.find(status);
        return it == statuses.end() ? lua::AiStatusResult::Nil : it->second.result;
    }
    bool target_valid(int32_t target) override {
        const Slot* s = slot_of(target);
        return s && s->alive;
    }
    ObjectHandle target_object(int32_t target) override {
        const Slot* s = slot_of(target);
        if (!s || !s->alive || !s->t.is_unit()) return {};
        const ObjectHandle h = store.find(s->t.object_id);
        return store.alive(h) ? h : ObjectHandle{};
    }
    ObjectHandle find_target_object(int32_t target) override { return target_object(target); }
    bool target_position(int32_t target, Vec3& out) override {
        const Slot* s = slot_of(target);
        if (!s || !s->alive) return false;
        const Vec3f p = slot_position(*s);
        out = {p.x, p.y, p.z};
        return true;
    }
    double target_distance(int32_t target, const lua::AiArg& other) override {
        const Slot* s = slot_of(target);
        Vec3f b;
        if (!s || !arg_position(other, {}, b)) return -1.0;
        return dist3(slot_position(*s), b);
    }
    double budget_op(int32_t, lua::AiBudgetOp, double, std::string_view) override { return 0.0; }  // §4.1: no tactical budget
    int32_t budget_wait(int32_t script, lua::AiBudgetOp, double) override { return new_status(script, -1, StatusKind::Done); }
    int32_t free_store_count(int32_t script, int which) override;
    bool free_store_has(int32_t script, ObjectHandle unit) override;
    bool unit_in_transit(ObjectHandle) override { return false; }
    bool unit_safe(ObjectHandle) override { return true; }
    bool free_store_move(int32_t, ObjectHandle, const lua::AiArg&) override { return false; }
    int32_t find_target(int32_t script, const lua::AiFindTargetRequest& request) override;
    int32_t find_stage_area(int32_t, const lua::AiArg&, const lua::AiArg&, const lua::AiArg&) override { return -1; }
    lua::AiGlobalValue global_value(std::string_view name) override {
        if (gv_store && cfg.ai_lane) return gv_view.get(name);  // sp3 slice 4e: the lane's copy
        if (gv_store) return gv_store->get(name);  // Int-final: the session-wide table
        const auto it = globals.find(std::string(name));
        return it == globals.end() ? lua::AiGlobalValue{} : it->second;
    }
    void set_global_value(std::string_view name, const lua::AiGlobalValue& v) override {
        if (gv_store && cfg.ai_lane) {  // sp3 slice 4e: the copy now, the session table at the due tick
            gv_view.set(name, v);
            gv_out.emplace_back(std::string(name), v);
            return;
        }
        if (gv_store) return gv_store->set(name, v);  // Int-final
        if (v.kind == lua::AiGlobalValue::Nil) globals.erase(std::string(name));
        else globals[std::string(name)] = v;
    }
