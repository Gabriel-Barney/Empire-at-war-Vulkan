// TacticalAiWorld::Impl member declarations. Included inside the class in tactical_ai_impl.hpp.
    // ================= lua::AiTacticalScriptHost =================
    bool wants_order_caller() const override { return logging(); }
    void order_caller(std::string_view function) override { guard_diag.caller = function; }
    int32_t tf_tactical_order(int32_t tf, lua::AiTacticalOrder order, const lua::AiArg& dest, const lua::AiPoint& point,
                              double number, bool flag) override;
    int32_t tf_attack_target(int32_t tf, const lua::AiArg& target, std::string_view hardpoint) override;
    int32_t tf_reinforce(int32_t tf, const lua::AiArg& target, const lua::AiPoint& point, double max_wait) override;
    int32_t tf_build_all(int32_t tf) override;
    int32_t tf_build(int32_t tf, std::string_view type_name, const lua::AiArg& pad) override;
    std::vector<ObjectHandle> tf_reserved_pads(int32_t tf) override {
        std::vector<ObjectHandle> out;
        TfRec* t = tf_rec(tf);
        // skai t17 (SKAI_T17_SPACE_BUILD_RE §1.1, 0x66fb30: the TF gets its PP pairs at creation): the pad picks are the
        // TF's from plan start, so BuildRefinerySpace.lua's Get_Reserved_Build_Pads before its Build sees them.
        if (t && t->reservations.empty()) claim_pads(*t);
        if (t)
            for (const auto& [pad, type] : t->reservations) {
                const ObjectHandle h = store.find(pad);
                if (store.alive(h)) out.push_back(h);
            }
        return out;
    }
    bool tf_withdraw(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        if (!t) return false;
        cmd::EventData ev(cmd::EventType::Retreat);
        ev.set("request", 1);
        return order(t->player, ev, [&] { return "withdraw (tf " + t->name + ")"; }) == cmd::RejectReason::None;
    }
    double tf_self_threat(int32_t tf, bool sum) override {
        TfRec* t = tf_rec(tf);
        if (!t) return 0.0;
        std::vector<SelfThreatUnit> u;
        for (const ObjectHandle h : t->units) {
            const PerceptionObject* o = store.alive(h) ? object(id_of(h)) : nullptr;
            SelfThreatUnit s;
            s.alive = o != nullptr;
            s.has_type = o && o->type >= 0;
            s.combat_power = o ? o->combat_power : 0.0f;
            u.push_back(s);
        }
        return static_cast<double>(sum ? self_threat_sum(u) : self_threat_max(u));
    }
    double tf_distance(int32_t tf, const lua::AiArg& other, const lua::AiPoint& point) override {
        TfRec* t = tf_rec(tf);
        Vec3f b;
        if (!t || !arg_position(other, point, b)) return -1.0;
        prune_tf(*t);
        // S7 t27 (AI_TACTICAL §7.3.2): Get_Distance takes the task-force position (vf46), so an empty task force measures
        // from (0, 0, 0) like every other position-convertible use, not nil.
        return dist3(tf_center(*t), b);
    }
    void tf_set_targeting_priorities(int32_t tf, std::string_view set) override {
        if (TfRec* t = tf_rec(tf)) t->priorities = std::string(set);  // [port] recorded; combat priority sets not switched
    }
    // mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning and Release_Reinforcements").
    void tf_enable_attack_positioning(int32_t tf, bool on) override;
    void tf_release_reinforcements(int32_t tf) override;
    // S7 t21 Prepare_Ambush (AI_TACTICAL §7.3.1), after the binding's argument checks.
    int32_t tf_prepare_ambush(int32_t tf, const lua::AiArg& target, int direction, double min_dist, double threat, bool zone_path,
                              std::string* name) override;
    // S7 t15 A1: the task-force Activate_Ability's AbilityBlockStatus (MOVEMENT §3.1.1 step 6).
    int32_t tf_activate_ability_units(int32_t tf, std::string_view ability, bool on, const lua::AiArg& target,
                                      const std::vector<std::pair<ObjectHandle, bool>>& units) override;
    std::string tf_name(int32_t tf) override {
        const TfRec* t = tf_rec(tf);
        return t ? t->name : std::string();
    }
    // --- L1 final (script_remaining.hpp) ---
    // Add_Force(unit): a live unit of the task force's player held by no task force joins it [port].
    bool tf_add_unit(int32_t tf, ObjectHandle unit) override {
        TfRec* t = tf_rec(tf);
        if (!t || !unit_ok(unit, t->player) || tf_owns(unit)) return false;
        t->units.push_back(unit);
        return true;
    }
    // TaskForceClass.Get_AI_Power_Vs_Unit (L1_S4_REMAINING §2.12, tactical only; #1530): sum over the TF's units of
    // perception combat power x contrast weight against the target (1.0 when no contrast row matches) minus target power.
    double ai_power_vs(const lua::AiArg& self, const lua::AiArg& other) override {
        TfRec* t = tf_rec(self.task_force);
        if (!t) return -1.0;
        ObjectHandle target = other.object;
        if (!target && other.target >= 0) target = target_object(other.target);
        const PerceptionObject* to = target && store.alive(target) ? object(id_of(target)) : nullptr;
        const PerceptionType* tb = to ? w.type_of(*to) : nullptr;
        const galactic::ContrastTable* ct = tb ? battle().contrast() : nullptr;
        double sum = 0.0;
        for (const ObjectHandle h : t->units) {
            const PerceptionObject* o = store.alive(h) ? object(id_of(h)) : nullptr;
            if (!o) continue;
            double weight = 1.0;
            if (ct && tb) {
                if (const PerceptionType* ta = w.type_of(*o)) {
                    if (const std::optional<float> cw = tactical::contrast_weight_against(*ct, ta->name, ta->category, tb->category))
                        weight = static_cast<double>(*cw);
                }
            }
            sum += static_cast<double>(o->combat_power) * weight;
        }
        if (to) sum -= static_cast<double>(to->combat_power);
        return sum;
    }
    // GameObjectWrapper.Explore_Area(target) (§2.3): an ExploreAreaBlockStatus over the one unit: a move to the
    // target's position [port: the exploration helper's least-recently-seen point is not modelled]; finished when the
    // unit stops (or dies).
    int32_t unit_explore_area(int32_t script, ObjectHandle unit, int32_t target) override;
    // --- end L1 final ---
    ObjectHandle find_deadly_enemy(int32_t script, const lua::AiArg& source, double radius, int32_t player) override;
    bool most_defended_position(int32_t script, const lua::AiArg& source, const lua::AiPoint& point, int32_t player,
                                lua::AiPoint& out) override;
    bool project_by_unit_range(ObjectHandle unit, const lua::AiArg& other, const lua::AiPoint& point, lua::AiPoint& out) override {
        if (!store.alive(unit)) return false;
        Vec3f p;
        if (!arg_position(other, point, p)) return false;
        // t48: [port] a live object outside the snapshot (a battle unit already dead or retreated, an object newer than the last
        // service) has no weapon data: range 0. Before, the nil result made the scripts' Move_To fail on a target TestValid accepted.
        const PerceptionObject* u = object(id_of(unit));
        const std::optional<Vec3f> r = tactical::project_by_unit_range(w, u, pos_of(unit), p);
        if (!r) return false;
        out.present = true;
        out.x = r->x;
        out.y = r->y;
        out.z = r->z;
        return true;
    }
    int is_good_against(ObjectHandle unit, ObjectHandle other) override {
        const galactic::ContrastTable* ct = battle().contrast();
        const PerceptionObject* a = store.alive(unit) ? object(id_of(unit)) : nullptr;
        const PerceptionObject* b = store.alive(other) ? object(id_of(other)) : nullptr;
        if (!ct || !a || !b) return -1;
        const PerceptionType* ta = w.type_of(*a);
        const PerceptionType* tb = w.type_of(*b);
        if (!ta || !tb) return -1;
        return tactical::is_good_against(*ct, ta->name, ta->category, tb->category) ? 1 : 0;
    }
    bool evaluate_perception(int32_t script, std::string_view name, int32_t player, const lua::AiArg& target, double& out) override {
        (void)script;
        if (!w.is_player(player)) return false;
        int32_t handle = -1;
        if (target.target >= 0) {
            const Slot* s = slot_of(target.target);
            if (!s) return false;
            handle = s->handle;
        } else if (target.object) {
            const int32_t id = id_of(target.object);
            handle = perc.handle_of_object(id);
            if (handle < 0) handle = perc.register_unit(w, id);
            if (handle < 0) return false;
        }
        return evaluate(player, std::string(name), handle, out);
    }
    // #1403 EvaluateTypeList's tactical branch (0x69b670 [H]): Target[.Location].EnemyUnitsBitfield with one parameter per
    // entry, the Location step for a unit target only. [port] Each entry is its own one-parameter equation (its bit 0),
    // so the bit order of a many-parameter bitfield (types first here) does not matter; the equations live in a private
    // set (etl_eqs, built on the sim thread, never shared with the goal evaluators) and are kept by text.
    int evaluate_type_list(int32_t script, int32_t player, const lua::AiArg& target,
                           const std::vector<lua::AiTacticalScriptHost::TypeListQuery>& entries, std::vector<uint8_t>& out) override {
        (void)script;
        out.clear();
        if (!w.is_player(player)) return 0;
        int32_t handle = -1;
        if (target.target >= 0) {
            const Slot* s = slot_of(target.target);
            if (!s) return 0;
            handle = s->handle;
        } else if (target.object) {
            const int32_t id = id_of(target.object);
            handle = perc.handle_of_object(id);
            if (handle < 0) handle = perc.register_unit(w, id);
        }
        if (!perc.is_target(handle)) return 0;
        const bool unit = perc.target(handle).kind == PerceptionTarget::Kind::Unit;
        for (const lua::AiTacticalScriptHost::TypeListQuery& e : entries) {
            std::string text = unit ? "Variable_Target.Location.EnemyUnitsBitfield {" : "Variable_Target.EnemyUnitsBitfield {";
            text += e.category ? "Parameter_Category = GameObjectCategoryType[" + e.name + "]}" : "Parameter_Type = \"" + e.name + "\"}";
            uint32_t eq = kUnresolved;
            if (const auto it = etl_index.find(text); it != etl_index.end()) {
                eq = it->second;
            } else {
                eq = etl_eqs.add("ETL" + std::to_string(etl_index.size()), text);
                if (eq != kUnresolved) etl_eqs.link();
                etl_index.emplace(text, eq);
            }
            if (eq == kUnresolved) return 0;
            EvalContext c = eval_context(player, handle);
            c.rng = &rng.synced();
            const EvalResult r = perc.evaluate(etl_eqs, eq, c, w);
            ++eval_count;
            if (!r.ok) return 0;
            out.push_back(r.value != 0.0 ? 1 : 0);
        }
        return 1;
    }
