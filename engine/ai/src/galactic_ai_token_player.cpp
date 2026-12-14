#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

bool GalacticSimTokenResolver::Impl::resolve_player(int32_t pl, std::string_view k, std::span<const Param> params, double& out) const {
    if (!valid_player(pl)) return false;  // unbound root (no human, no opponent) [H]
    const gal::PlayerState& ps = players[static_cast<size_t>(pl)];
    const bool self = pl == ctx.self;
    if (k == "PLANETSCONTROLLEDUNNORMALIZED" || k == "PLANETSCONTROLLED")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            v = static_cast<double>(owned(pl).size());
            if (k == "PLANETSCONTROLLED") {
                size_t n = 0;
                for (const gal::PlanetState& q : planets) n += q.is_planet ? 1u : 0u;
                v = n ? v / static_cast<double>(n) : 0.0;
            }
            return true;
        }, out);
    if (k == "SPACETOTALUNNORMALIZED" || k == "GROUNDTOTALUNNORMALIZED")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            v = player_total(pl, k == "SPACETOTALUNNORMALIZED", category_param(params));
            return true;
        }, out);
    if (k == "SPACEDEFENDEDPLANETS" || k == "GROUNDDEFENDEDPLANETS")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            const std::vector<size_t> o = owned(pl);
            if (o.empty()) {
                v = 0.0;
                return true;
            }
            double s = 0.0;
            for (const size_t p : o) {
                double x = 0.0;
                if (!has_force(p, !self, k == "SPACEDEFENDEDPLANETS", {}, x)) return false;
                s += x;
            }
            v = s / static_cast<double>(o.size());
            return true;
        }, out);
    if (k == "MAXEDSTARBASES" || k == "MAXEDGROUNDBASES")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            const std::vector<size_t> o = owned(pl);
            if (o.empty()) {
                v = 0.0;
                return true;
            }
            int32_t maxed = 0;
            for (const size_t p : o) {
                const bool ground = k == "MAXEDGROUNDBASES";
                const int32_t mx = ground ? std::min(5, max_ground_base(p)) : max_space_base(p);
                const int32_t lv = ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level;
                if (mx == 0 || lv == mx) ++maxed;
            }
            v = static_cast<double>(maxed) / static_cast<double>(o.size());
            return true;
        }, out);
    if (k == "MAXSTARBASELEVEL" || k == "MAXSTARBASELEVELUNNORMALIZED" || k == "MAXGROUNDBASELEVEL" ||
        k == "MAXGROUNDBASELEVELUNNORMALIZED")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            const bool ground = k.substr(0, 9) == "MAXGROUND";
            int32_t mx = 0;
            for (const size_t p : owned(pl))
                mx = std::max(mx, ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level);
            const int32_t gmax = ground ? rules.constants.max_groundbase_level : rules.constants.max_starbase_level;
            v = k.find("UNNORMALIZED") != std::string_view::npos ? mx : mx / gc_int(gmax);  // max of Target.<X>Level
            return true;
        }, out);
    if (k == "NUMSTARBASEOFLEVEL" || k == "NUMGROUNDBASEOFLEVEL" || k == "NUMSTRUCTURE" || k == "HASSTARBASEOFLEVEL" ||
        k == "HASGROUNDBASEOFLEVEL" || k == "HASSTRUCTURE")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            int32_t n = 0;
            const bool structure = k == "NUMSTRUCTURE" || k == "HASSTRUCTURE";
            const bool ground = k.find("GROUND") != std::string_view::npos;
            const bool ok = count_owned(pl, [&](size_t p, double& x) {
                return structure ? has_structure(p, params, false, x) : has_base_of_level(p, ground, params, x);
            }, n);
            if (!ok) return false;
            double count = 1.0;
            param_number(params, "Parameter_Count", count);
            const int32_t num = std::max(0, n - static_cast<int32_t>(count + 0.5) + 1);
            v = k.substr(0, 3) == "NUM" ? static_cast<double>(num) : b2d(num > 0);
            return true;
        }, out);
    if (k == "STRUCTURECOUNT")
        return cached(token_spec(TokenScope::Player, "STRUCTURECOUNT"), true, pl, params, [&](double& v) {
            v = 0.0;
            for (const size_t p : owned(pl)) {
                double x = 0.0;
                if (!has_structure(p, params, true, x)) return false;
                v += x;
            }
            return true;
        }, out);
    if (k == "WORSTISLANDFRACTIONOFLARGEST") {
        if (!self) return out = 0.0, true;
        Islands is = islands(pl);
        if (is.sizes.size() < 2) return out = 0.0, true;
        std::sort(is.sizes.begin(), is.sizes.end(), std::greater<int32_t>());
        return out = static_cast<double>(is.sizes[1]) / static_cast<double>(is.sizes[0]), true;
    }
    // AverageGroundbase / AverageStarbase, GalacticPlayerPerceptualEvaluator 0x666df0 through the thunks 0x667100 /
    // 0x667110 (token GroundbaseLevel / StarbaseLevel) [H] (#692): the mean of that target token over the target-list
    // planets whose TargetPlayerID (truncated to int) is the root's id, summed in list order as doubles; 0 when the
    // player owns none; a planet whose evaluation fails fails the token. Lifetimes 5 / 9.
    if (k == "AVERAGEGROUNDBASE" || k == "AVERAGESTARBASE") {
        const std::string_view leaf = k == "AVERAGEGROUNDBASE" ? "GROUNDBASELEVEL" : "STARBASELEVEL";
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            v = 0.0;
            int32_t n = 0;
            for (size_t p = 0; p < planets.size(); ++p) {
                if (!planets[p].is_planet) continue;
                double id = 0.0, x = 0.0;
                if (!resolve_target(p, "TARGETPLAYERID", {}, id)) return false;
                if (static_cast<int32_t>(id) != pl) continue;
                if (!resolve_target(p, leaf, {}, x)) return false;
                v += x;
                ++n;
            }
            if (v != 0.0) v /= static_cast<double>(n);
            return true;
        }, out);
    }
    if (k == "ANYCURRENTTHREATS")
        return cached(token_spec(TokenScope::Player, "ANYCURRENTTHREATS"), true, pl, params, [&](double& v) {
            v = 0.0;
            if (ps.human) return true;
            for (size_t p = 0; p < planets.size() && v == 0.0; ++p) {
                const gal::PlanetState& q = planets[p];
                if (!q.is_planet || !valid_player(q.owner) || !players[static_cast<size_t>(q.owner)].human) continue;
                bool human_orbit = false;
                for (const uint32_t f : q.orbit)
                    human_orbit = human_orbit || (f < sim.fleets().size() && sim.fleets()[f].alive &&
                                                  valid_player(sim.fleets()[f].owner) &&
                                                  players[static_cast<size_t>(sim.fleets()[f].owner)].human);
                if (!human_orbit) continue;
                for (const uint32_t n : r.neighbours_[p])
                    if (planets[n].owner == pl) v = 1.0;
            }
            return true;
        }, out);
    if (k == "AVERAGEAGEOFSPACEINTELLIGENCE" || k == "AVERAGEAGEOFGROUNDINTELLIGENCE") {
        if (!self) return false;  // Self only [H]
        return out = 0.0, true;   // fog off: TimeLastSeen = 0
    }
    if (k == "BUDGETFRACTIONTOBUILD")  // 0x667120 (A2H_GALACTIC_AI_RE §2) [H]
        return cached(token_spec(TokenScope::Player, "BUDGETFRACTIONTOBUILD"), true, pl, params, [&](double& v) {
            if (!self) {  // step 1: another root player -> 0
                v = 0.0;
                return true;
            }
            if (!r.hooks_.budget) return false;  // no goal system
            // Step 2: Parameter_Type (absent / unknown: fail); Parameter_Category default -1 = every category.
            const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
            const uint32_t t = names.empty() ? gal::kNoIndex : rules.find_type(names[0]);
            if (t == gal::kNoIndex) return false;
            const std::vector<std::string_view> cats = param_texts(params, "Parameter_Category");
            float rate = 0.0f, pool = 0.0f;
            if (!r.hooks_.budget(pl, cats.empty() ? std::string_view{} : cats[0], rate, pool)) return false;
            // Step 3: R = cost and T = btime without a planet (T0, GALACTIC_ECONOMY §2.3); queue q as the planet queues.
            const gal::TypeInfo& ti = rules.types[t];
            const float cost = static_cast<float>(ti.build_cost);
            float R = cost;
            float T = gal::econ::build_time_t0(ti.build_time_seconds, rules.constants.production_speed_factor);
            const uint32_t q = ti.build_cost >= 1 && sim.queue_kind(t) == gal::kGroundQueue ? 0u : 1u;
            bool inprog = false;
            // Step 4: the head entry of queue q of every target-list planet, in list order.
            for (size_t p = 0; p < planets.size(); ++p) {
                if (!planets[p].is_planet) continue;
                const std::vector<gal::BuildEntry>& queue = planets[p].queue[q];
                if (queue.empty()) continue;
                const gal::BuildEntry& e = queue.front();
                if (e.type != t || e.player != pl) continue;
                // p = clamp(1 - remaining (cached at the last advance) / T, 0, 1) [H]; [port] a 0 build time is done.
                const float prog = e.build_time > 0.0f ? std::clamp(1.0f - e.remaining / e.build_time, 0.0f, 1.0f) : 1.0f;
                const int64_t left = std::max<int64_t>(0, static_cast<int64_t>(e.start) + e.duration - sim.frame());
                const float rem = static_cast<float>(left) / static_cast<float>(kAiFps);  // live timer (0x4ad310)
                const QueueTask task = r.hooks_.queue_task ? r.hooks_.queue_task(pl, static_cast<int32_t>(p), q) : QueueTask{};
                if (task.kind == QueueTask::Kind::None || task.kind == QueueTask::Kind::EndedReclaimed) {
                    v = 0.0;  // the whole token returns 0 at once [H]
                    return true;
                }
                if (task.kind == QueueTask::Kind::Ended) continue;
                R = std::min(R, (1.0f - prog) * cost);
                R = std::min(R, task.alloc);                    // 0x6928c0 (0 without a budget)
                R = R - std::min(task.alloc, task.a + task.c);  // 0x692ca0: the goal's "have"
                T = std::min(T, rem);
                T = std::min(T, std::max(task.h, 0.0f));        // 0x692840 (0 without a budget)
                inprog = true;
            }
            // Steps 5-6: D = (double)(T x rate) (+ pool when nothing is in progress); R / D, 1e18f for D <= 0.
            double D = static_cast<double>(T * rate);
            if (!inprog) D += static_cast<double>(pool);
            if (R < 0.0001f) v = 0.0;
            else if (D > 0.0) v = static_cast<double>(R) / D;
            else v = static_cast<double>(1.0e18f);
            return true;
        }, out);
    if (k == "CANADVANCETECH")
        return cached(token_spec(TokenScope::Player, "CANADVANCETECH"), true, pl, params, [&](double& v) {
            const uint32_t t = next_tech_type(pl);
            v = 0.0;
            if (t == gal::kNoIndex) return true;
            for (size_t p = 0; p < planets.size() && v == 0.0; ++p) {
                if (!planets[p].is_planet) continue;
                for (const auto& q : planets[p].queue)
                    for (size_t i = 0; i < q.size() && i < 2; ++i)
                        if (q[i].type == t && q[i].player == pl) v = 1.0;
                if (galactic_ai_can_build(sim, pl, t, static_cast<PlanetIndex>(p))) v = 1.0;
            }
            return true;
        }, out);
    if (k == "HASTECHTOPRODUCE")
        return cached(token_spec(TokenScope::Player, "HASTECHTOPRODUCE"), true, pl, params, [&](double& v) {
            if (!has_param(params, "Parameter_Type")) return false;
            bool any = false;
            for (const std::string_view n : param_texts(params, "Parameter_Type")) {
                const uint32_t t = rules.find_type(n);
                if (t == gal::kNoIndex) continue;
                const gal::TypeInfo& ti = rules.types[t];
                const bool aff = ti.affiliation.empty() ||
                                 std::find(ti.affiliation.begin(), ti.affiliation.end(), ps.faction) != ti.affiliation.end();
                any = any || (aff && ti.tech_level <= ps.tech_level);
            }
            v = b2d(any);
            return true;
        }, out);
    if (k == "GROSSINCOMEUNNORMALIZED" || k == "NETINCOMEUNNORMALIZED")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            v = gross_income(pl);  // credits per income cycle (0x667fb0) [H]
            if (k == "NETINCOMEUNNORMALIZED") {  // 0x66a420: Gross - Unn (a non-Self root: A2I_TOKENS_RE §1.1) [H]
                double m = 0.0;
                if (!maintenance_unnormalized(pl, self, m)) return false;
                v -= m;
            }
            return true;
        }, out);
    // 0x66a730(numerator, denominator) (A2I_TOKENS_RE §1.4) [H]: both paths on the root with no parameters; either
    // failing fails; den = 0: 0 when num = 0, else fail; otherwise num / den, no clamp (a negative net stays negative).
    if (k == "GROSSINCOMENBPTM" || k == "GROSSINCOMENBTF" || k == "NETINCOMENBPTM" || k == "NETINCOMENBTF")
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            double num = 0.0, den = 0.0;
            if (!resolve_player(pl, k.substr(0, 3) == "NET" ? "NETINCOMEUNNORMALIZED" : "GROSSINCOMEUNNORMALIZED", {}, num)) return false;
            const bool all = k.find("NBPTM") != std::string_view::npos;
            if (!resolve_player(pl, all ? "MAXALLPLANETSINCOMEUNNORMALIZED" : "MAXOWNEDPLANETSINCOMEUNNORMALIZED", {}, den)) return false;
            if (den == 0.0) {
                if (num != 0.0) return false;
                v = 0.0;
                return true;
            }
            v = num / den;
            return true;
        }, out);
    // MaxAllPlanetsIncomeUnnormalized 0x6698f0 [H]: Σ potential income over every target-list planet (each float term
    // cast to double), lifetime -1 (computed once, kept for the game). MaxOwnedPlanetsIncomeUnnormalized 0x669ca0 [H]:
    // the same over the planets whose TargetPlayerID (truncated to int) is the root's id; lifetime 7.
    if (k == "MAXALLPLANETSINCOMEUNNORMALIZED" || k == "MAXOWNEDPLANETSINCOMEUNNORMALIZED") {
        const bool all = k == "MAXALLPLANETSINCOMEUNNORMALIZED";
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            v = 0.0;
            for (size_t p = 0; p < planets.size(); ++p) {
                if (!planets[p].is_planet) continue;
                if (!all) {
                    double id = 0.0;
                    if (!resolve_target(p, "TARGETPLAYERID", {}, id)) return false;
                    if (static_cast<int32_t>(id) != pl) continue;
                }
                v += potential_income(p);
            }
            return true;
        }, out);
    }
    if (k == "MAINTENANCE" || k == "MAINTENANCEUNNORMALIZED")  // 0x669110 / 0x669420 (A2H_GALACTIC_AI_RE §3) [H]
        return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
            if (!maintenance_unnormalized(pl, self, v)) return false;
            if (k == "MAINTENANCE") {  // Unn / GrossIncomeUnnormalized, 0 when the gross is 0
                const double g = gross_income(pl);
                v = g == 0.0 ? 0.0 : v / g;
            }
            return true;
        }, out);
    if (k == "TECHLEVEL") return out = ps.tech_level, true;
    if (k == "ISFACTION") return is_faction(pl, params, out);
    if (k == "ISDIFFICULTY") {
        if (!has_param(params, "Parameter_Difficulty_Level_Type")) return false;
        const int32_t d = ps.human || !r.hooks_.difficulty ? -1 : r.hooks_.difficulty(pl);
        if (d < 0) return out = 0.0, true;
        static constexpr std::string_view kNames[] = {"EASY", "NORMAL", "HARD"};
        bool is = false;
        for (const std::string_view n : param_texts(params, "Parameter_Difficulty_Level_Type"))
            is = is || (d < 3 && ai_iequal(kNames[d], n));
        return out = b2d(is), true;
    }
    if (k == "CREDITSUNNORMALIZED") {
        double c = 0.0;
        if (!ps.human && r.hooks_.ai_credits && r.hooks_.ai_credits(pl, c)) return out = c, true;
        return out = ps.account.credits, true;
    }
    if (k == "HASUNIT")
        return cached(token_spec(TokenScope::Player, "HASUNIT"), true, pl, params, [&](double& v) {
            if (!has_param(params, "Parameter_Type")) return false;
            const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
            double count = 1.0, complete = 0.0;
            param_number(params, "Parameter_Count", count);
            param_number(params, "Parameter_Only_Consider_Complete", complete);
            auto n = static_cast<int32_t>(count);
            // q2f t01 [H] (STRATEGIC_GAPS §1.7, A1_READINGS §29): the original's walk sees a company's transport (its
            // 0x3973b0 type = the company type) and each Company_Units member as its own object; the port keeps one
            // object per company, so its members are counted from the company type.
            player_objects(pl, [&](ObjectHandle u) {
                const uint32_t t = st.type(u);
                n -= type_named(t, names) ? 1 : 0;
                if (t < rules.types.size())
                    for (const uint32_t m : rules.types[t].company_units) n -= type_named(m, names) ? 1 : 0;
            });
            if (!(complete > 0.0))
                for (const gal::PlanetState& q : planets)
                    for (const auto& queue : q.queue)
                        for (const gal::BuildEntry& e : queue) n -= e.player == pl && type_named(e.type, names) ? 1 : 0;
            v = b2d(n <= 0);
            return true;
        }, out);
    if (k == "ACTIVEGOALS") {  // 0x6e0490 (A2H_GALACTIC_AI_RE §1) [H]
        // Exactly one Parameter_Category holding the category value: none, or a repeated parameter (a list value),
        // fails the token (0x5f4780 has no default) [H / M].
        const Param* cat = nullptr;
        int32_t n_cat = 0;
        for (const Param& p : params)
            if (ai_iequal(p.name, "Parameter_Category")) {
                cat = &p;
                ++n_cat;
            }
        if (n_cat != 1 || !r.hooks_.active_goals) return false;
        // One value: an AIGoalCategoryType literal carries exactly one name (A2I_TOKENS_RE §3.3).
        const std::vector<std::string_view> names = param_texts(std::span<const Param>(cat, 1), "Parameter_Category");
        if (names.size() != 1) return false;
        int32_t n = 0;
        if (!r.hooks_.active_goals(pl, names[0], n)) return false;
        return out = static_cast<double>(n), true;
    }
    if (k == "STORYTRIGGER") {
        const std::vector<std::string_view> n = param_texts(params, "Parameter_Name");
        if (n.empty()) return false;
        return out = b2d(r.hooks_.story_flag && r.hooks_.story_flag(pl, n[0], -1)), true;  // 0x6e08e0: target none
    }
    // q6 t03 (AI_GALACTIC_TOKENS §8.2) [H]: leaves 0x66b950 / 0x66b900 / 0x66b8b0 / 0x66b860, lifetime 0, no parameters,
    // no Self check, never fail: (NOW - stamp) / FPS seconds (int subtraction, NOW = the global logic frame), or the
    // float 1e18 widened to double when the player was never stamped.
    if (k == "TIMESINCESPACEDEFENDER" || k == "TIMESINCESPACEATTACKER" || k == "TIMESINCEGROUNDDEFENDER" ||
        k == "TIMESINCEGROUNDATTACKER") {
        const int which = k == "TIMESINCESPACEDEFENDER" ? 0 : k == "TIMESINCESPACEATTACKER" ? 1 : k == "TIMESINCEGROUNDDEFENDER" ? 2 : 3;
        const int32_t s = r.player_stamp(which, pl);
        out = s < 0 ? static_cast<double>(1.0e18f) : static_cast<double>(r.logic_frame_ - s) / static_cast<double>(kAiFps);
        return true;
    }
    // q6 t03 BudgetAllocation 0x6e0560 (§8.3) [H]: Self only, else the leaf fails; lifetime 2 s; the weight of the
    // Parameter_Category key in Self's budget, 0.0 for a key it does not hold.
    if (k == "BUDGETALLOCATION") {
        if (!self) return false;
        return cached(token_spec(TokenScope::Player, "BUDGETALLOCATION"), true, pl, params, [&](double& v) {
            return r.hooks_.budget_weight && r.hooks_.budget_weight(pl, budget_key(params), v);
        }, out);
    }
    // galab t06 (GALAB_ABILITIES_RE §8) [H]: HomePlanet = a root lookup of the planet "Planet_<type name>" for the
    // player's home planet type (player +0x188: the campaign Home_Location of the player's faction, set at campaign
    // setup). The rest of the path is that planet's target token (Self.HomePlanet.Type.Token = its type token, as
    // Target.Type.Token). No home planet (no Home_Location for the faction): the root is unbound and the leaf fails.
    if (k.substr(0, 11) == "HOMEPLANET.") {
        const PlanetIndex h = sim.home_planet(pl);
        if (h >= planets.size() || !valid_planet(static_cast<int32_t>(h))) return false;
        return resolve_target(static_cast<size_t>(h), k.substr(11), params, out);
    }
    return no_path();  // other player tokens are not registered here
}

}  // namespace alamo::ai
