#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

bool GalacticSimTokenResolver::Impl::ensure_owned_planets() const {
    if (!graph_cache_valid()) return false;
    auto& fm = r.fmemo_;
    if (fm.owned_planets_ready.load(std::memory_order_acquire)) return true;
    const bool need_lock = r.cache_.locking_needed();
    std::unique_lock<std::shared_mutex> lock(fm.graph_mu, std::defer_lock);
    if (need_lock) lock.lock();
    if (fm.owned_planets_ready.load(std::memory_order_relaxed)) return true;
    const size_t pn = players.size();
    if (fm.owned_planets.size() < pn) fm.owned_planets.resize(pn);
    for (auto& v : fm.owned_planets) v.clear();
    uint32_t total = 0;
    for (size_t i = 0; i < planets.size(); ++i) {
        if (!planets[i].is_planet) continue;
        ++total;
        const int32_t o = political_player(i);
        if (o >= 0 && static_cast<size_t>(o) < pn)
            fm.owned_planets[static_cast<size_t>(o)].push_back(static_cast<PlanetIndex>(i));
    }
    fm.total_planets = total;
    fm.owned_planets_ready.store(true, std::memory_order_release);
    return true;
}

bool GalacticSimTokenResolver::Impl::resolve_player(int32_t pl, std::string_view k, std::span<const Param> params, double& out, uint32_t k_hash) const {
    if (!valid_player(pl)) return false;  // unbound root (no human, no opponent) [H]
    if (k.size() > 11 && k[0] == 'H' && k.starts_with("HOMEPLANET.")) {
        const PlanetIndex h = sim.home_planet(pl);
        if (h >= planets.size() || !valid_planet(static_cast<int32_t>(h))) return false;
        return resolve_target(static_cast<size_t>(h), k.substr(11), params, out);
    }
    const gal::PlayerState& ps = players[static_cast<size_t>(pl)];
    const bool self = pl == ctx.self;
    const uint32_t kh = k_hash != 0 ? k_hash : token_key_hash(k);
    switch (kh) {
        case token_key_hash("PLANETSCONTROLLEDUNNORMALIZED"):
        case token_key_hash("PLANETSCONTROLLED"):
            if (k == "PLANETSCONTROLLEDUNNORMALIZED" || k == "PLANETSCONTROLLED")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    size_t owned_n = 0, total_n = 0;
                    if (ensure_owned_planets()) {
                        owned_n = r.fmemo_.owned_planets[static_cast<size_t>(pl)].size();
                        total_n = r.fmemo_.total_planets;
                    } else {
                        for (size_t i = 0; i < planets.size(); ++i) {
                            if (!planets[i].is_planet) continue;
                            ++total_n;
                            if (political_player(i) == pl) ++owned_n;
                        }
                    }
                    v = static_cast<double>(owned_n);
                    if (k == "PLANETSCONTROLLED")
                        v = total_n ? v / static_cast<double>(total_n) : 0.0;
                    return true;
                }, out);
            break;
        case token_key_hash("SPACETOTALUNNORMALIZED"):
        case token_key_hash("GROUNDTOTALUNNORMALIZED"):
            if (k == "SPACETOTALUNNORMALIZED" || k == "GROUNDTOTALUNNORMALIZED")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    v = player_total(pl, k == "SPACETOTALUNNORMALIZED", category_param(params));
                    return true;
                }, out);
            break;
        case token_key_hash("SPACEDEFENDEDPLANETS"):
        case token_key_hash("GROUNDDEFENDEDPLANETS"):
            if (k == "SPACEDEFENDEDPLANETS" || k == "GROUNDDEFENDEDPLANETS")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    const bool space = k == "SPACEDEFENDEDPLANETS";
                    size_t owned_n = 0;
                    double s = 0.0;
                    if (ensure_owned_planets()) {
                        const auto& owned = r.fmemo_.owned_planets[static_cast<size_t>(pl)];
                        owned_n = owned.size();
                        for (const PlanetIndex pi : owned) {
                            double x = 0.0;
                            if (!has_force(static_cast<size_t>(pi), !self, space, {}, x)) return false;
                            s += x;
                        }
                    } else {
                        for (size_t p = 0; p < planets.size(); ++p) {
                            if (!planets[p].is_planet || political_player(p) != pl) continue;
                            ++owned_n;
                            double x = 0.0;
                            if (!has_force(p, !self, space, {}, x)) return false;
                            s += x;
                        }
                    }
                    v = owned_n ? s / static_cast<double>(owned_n) : 0.0;
                    return true;
                }, out);
            break;
        case token_key_hash("MAXEDSTARBASES"):
        case token_key_hash("MAXEDGROUNDBASES"):
            if (k == "MAXEDSTARBASES" || k == "MAXEDGROUNDBASES")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    size_t owned_n = 0;
                    int32_t maxed = 0;
                    const bool ground = k == "MAXEDGROUNDBASES";
                    for_each_owned(pl, [&](size_t p) {
                        ++owned_n;
                        const int32_t mx = ground ? std::min(5, max_ground_base(p)) : max_space_base(p);
                        const int32_t lv = ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level;
                        if (mx == 0 || lv == mx) ++maxed;
                    });
                    v = owned_n ? static_cast<double>(maxed) / static_cast<double>(owned_n) : 0.0;
                    return true;
                }, out);
            break;
        case token_key_hash("MAXSTARBASELEVEL"):
        case token_key_hash("MAXSTARBASELEVELUNNORMALIZED"):
        case token_key_hash("MAXGROUNDBASELEVEL"):
        case token_key_hash("MAXGROUNDBASELEVELUNNORMALIZED"):
            if (k == "MAXSTARBASELEVEL" || k == "MAXSTARBASELEVELUNNORMALIZED" || k == "MAXGROUNDBASELEVEL" ||
                k == "MAXGROUNDBASELEVELUNNORMALIZED")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    const bool ground = k.substr(0, 9) == "MAXGROUND";
                    int32_t mx = 0;
                    for_each_owned(pl, [&](size_t p) {
                        mx = std::max(mx, ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level);
                    });
                    const int32_t gmax = ground ? rules.constants.max_groundbase_level : rules.constants.max_starbase_level;
                    v = k.find("UNNORMALIZED") != std::string_view::npos ? mx : mx / gc_int(gmax);
                    return true;
                }, out);
            break;
        case token_key_hash("NUMSTARBASEOFLEVEL"):
        case token_key_hash("NUMGROUNDBASEOFLEVEL"):
        case token_key_hash("NUMSTRUCTURE"):
        case token_key_hash("HASSTARBASEOFLEVEL"):
        case token_key_hash("HASGROUNDBASEOFLEVEL"):
        case token_key_hash("HASSTRUCTURE"):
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
            break;
        case token_key_hash("STRUCTURECOUNT"):
            if (k == "STRUCTURECOUNT")
                return cached(token_spec(TokenScope::Player, "STRUCTURECOUNT"), true, pl, params, [&](double& v) {
                    v = 0.0;
                    if (ensure_owned_planets()) {
                        for (const PlanetIndex pi : r.fmemo_.owned_planets[static_cast<size_t>(pl)]) {
                            double x = 0.0;
                            if (!has_structure(static_cast<size_t>(pi), params, true, x)) return false;
                            v += x;
                        }
                    } else {
                        for (size_t p = 0; p < planets.size(); ++p) {
                            if (!planets[p].is_planet || political_player(p) != pl) continue;
                            double x = 0.0;
                            if (!has_structure(p, params, true, x)) return false;
                            v += x;
                        }
                    }
                    return true;
                }, out);
            break;
        case token_key_hash("WORSTISLANDFRACTIONOFLARGEST"):
            if (k == "WORSTISLANDFRACTIONOFLARGEST") {
                if (!self) return out = 0.0, true;
                return out = with_islands(pl, [](const Islands& is) -> double {
                    if (is.sizes.size() < 2) return 0.0;
                    int32_t top1 = 0, top2 = 0;
                    for (const int32_t sz : is.sizes) {
                        if (sz >= top1) {
                            top2 = top1;
                            top1 = sz;
                        } else if (sz > top2) {
                            top2 = sz;
                        }
                    }
                    return top1 > 0 ? static_cast<double>(top2) / static_cast<double>(top1) : 0.0;
                }), true;
            }
            break;
        case token_key_hash("AVERAGEGROUNDBASE"):
        case token_key_hash("AVERAGESTARBASE"):
            if (k == "AVERAGEGROUNDBASE" || k == "AVERAGESTARBASE") {
                const std::string_view leaf_name = k == "AVERAGEGROUNDBASE" ? "GROUNDBASELEVEL" : "STARBASELEVEL";
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    v = 0.0;
                    int32_t n = 0;
                    if (ensure_owned_planets()) {
                        for (const PlanetIndex pi : r.fmemo_.owned_planets[static_cast<size_t>(pl)]) {
                            double x = 0.0;
                            if (!resolve_target(static_cast<size_t>(pi), leaf_name, {}, x)) return false;
                            v += x;
                            ++n;
                        }
                    } else {
                        for (size_t p = 0; p < planets.size(); ++p) {
                            if (!planets[p].is_planet) continue;
                            double id = 0.0, x = 0.0;
                            if (!resolve_target(p, "TARGETPLAYERID", {}, id)) return false;
                            if (static_cast<int32_t>(id) != pl) continue;
                            if (!resolve_target(p, leaf_name, {}, x)) return false;
                            v += x;
                            ++n;
                        }
                    }
                    if (v != 0.0) v /= static_cast<double>(n);
                    return true;
                }, out);
            }
            break;
        case token_key_hash("ANYCURRENTTHREATS"):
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
            break;
        case token_key_hash("AVERAGEAGEOFSPACEINTELLIGENCE"):
        case token_key_hash("AVERAGEAGEOFGROUNDINTELLIGENCE"):
            if (k == "AVERAGEAGEOFSPACEINTELLIGENCE" || k == "AVERAGEAGEOFGROUNDINTELLIGENCE") {
                if (!self) return false;
                return out = 0.0, true;
            }
            break;
        case token_key_hash("BUDGETFRACTIONTOBUILD"):
            if (k == "BUDGETFRACTIONTOBUILD")
                return cached(token_spec(TokenScope::Player, "BUDGETFRACTIONTOBUILD"), true, pl, params, [&](double& v) {
                    if (!self) {
                        v = 0.0;
                        return true;
                    }
                    if (!r.hooks_.budget) return false;
                    const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
                    const uint32_t t = names.empty() ? gal::kNoIndex : rules.find_type(names[0]);
                    if (t == gal::kNoIndex) return false;
                    const std::vector<std::string_view> cats = param_texts(params, "Parameter_Category");
                    float rate = 0.0f, pool = 0.0f;
                    if (!r.hooks_.budget(pl, cats.empty() ? std::string_view{} : cats[0], rate, pool)) return false;
                    const gal::TypeInfo& ti = rules.types[t];
                    const float cost = static_cast<float>(ti.build_cost);
                    float R = cost;
                    float T = gal::econ::build_time_t0(ti.build_time_seconds, rules.constants.production_speed_factor);
                    const uint32_t q = ti.build_cost >= 1 && sim.queue_kind(t) == gal::kGroundQueue ? 0u : 1u;
                    bool inprog = false;
                    for (size_t p = 0; p < planets.size(); ++p) {
                        if (!planets[p].is_planet) continue;
                        const std::vector<gal::BuildEntry>& queue = planets[p].queue[q];
                        if (queue.empty()) continue;
                        const gal::BuildEntry& e = queue.front();
                        if (e.type != t || e.player != pl) continue;
                        const float prog = e.build_time > 0.0f ? std::clamp(1.0f - e.remaining / e.build_time, 0.0f, 1.0f) : 1.0f;
                        const int64_t left = std::max<int64_t>(0, static_cast<int64_t>(e.start) + e.duration - sim.frame());
                        const float rem = static_cast<float>(left) / static_cast<float>(kAiFps);
                        const QueueTask task = r.hooks_.queue_task ? r.hooks_.queue_task(pl, static_cast<int32_t>(p), q) : QueueTask{};
                        if (task.kind == QueueTask::Kind::None || task.kind == QueueTask::Kind::EndedReclaimed) {
                            v = 0.0;
                            return true;
                        }
                        if (task.kind == QueueTask::Kind::Ended) continue;
                        R = std::min(R, (1.0f - prog) * cost);
                        R = std::min(R, task.alloc);
                        R = R - std::min(task.alloc, task.a + task.c);
                        T = std::min(T, rem);
                        T = std::min(T, std::max(task.h, 0.0f));
                        inprog = true;
                    }
                    double D = static_cast<double>(T * rate);
                    if (!inprog) D += static_cast<double>(pool);
                    if (R < 0.0001f) v = 0.0;
                    else if (D > 0.0) v = static_cast<double>(R) / D;
                    else v = static_cast<double>(1.0e18f);
                    return true;
                }, out);
            break;
        case token_key_hash("CANADVANCETECH"):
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
            break;
        case token_key_hash("HASTECHTOPRODUCE"):
            if (k == "HASTECHTOPRODUCE")
                return cached(token_spec(TokenScope::Player, "HASTECHTOPRODUCE"), true, pl, params, [&](double& v) {
                    const ParamResolvedRef pr_ref = param_resolved(params);
                    const ParamResolved& pr = *pr_ref;
                    if (!pr.has_type) return false;
                    bool any = false;
                    for (const uint32_t t : pr.type_ids_sorted) {
                        const gal::TypeInfo& ti = rules.types[t];
                        const bool aff = ti.affiliation.empty() ||
                                         std::find(ti.affiliation.begin(), ti.affiliation.end(), ps.faction) != ti.affiliation.end();
                        if (!aff) continue;
                        // FoC 0x668c02: an initial lock substitutes the explicit unlock for the level test.
                        if (ti.build_initially_locked ? sim.type_unlocked(pl, t) : ti.tech_level <= ps.tech_level) {
                            any = true;
                            break;
                        }
                    }
                    v = b2d(any);
                    return true;
                }, out);
            break;
        case token_key_hash("GROSSINCOMEUNNORMALIZED"):
        case token_key_hash("NETINCOMEUNNORMALIZED"):
            if (k == "GROSSINCOMEUNNORMALIZED" || k == "NETINCOMEUNNORMALIZED")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    v = gross_income(pl);
                    if (k == "NETINCOMEUNNORMALIZED") {
                        double m = 0.0;
                        if (!maintenance_unnormalized(pl, self, m)) return false;
                        v -= m;
                    }
                    return true;
                }, out);
            break;
        case token_key_hash("GROSSINCOMENBPTM"):
        case token_key_hash("GROSSINCOMENBTF"):
        case token_key_hash("NETINCOMENBPTM"):
        case token_key_hash("NETINCOMENBTF"):
            if (k == "GROSSINCOMENBPTM" || k == "GROSSINCOMENBTF" || k == "NETINCOMENBPTM" || k == "NETINCOMENBTF")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    double num = 0.0, den = 0.0;
                    if (!resolve_player(pl, k.substr(0, 3) == "NET" ? "NETINCOMEUNNORMALIZED" : "GROSSINCOMEUNNORMALIZED", {}, num))
                        return false;
                    const bool all = k.find("NBPTM") != std::string_view::npos;
                    if (!resolve_player(pl, all ? "MAXALLPLANETSINCOMEUNNORMALIZED" : "MAXOWNEDPLANETSINCOMEUNNORMALIZED", {}, den))
                        return false;
                    if (den == 0.0) {
                        if (num != 0.0) return false;
                        v = 0.0;
                        return true;
                    }
                    v = num / den;
                    return true;
                }, out);
            break;
        case token_key_hash("MAXALLPLANETSINCOMEUNNORMALIZED"):
        case token_key_hash("MAXOWNEDPLANETSINCOMEUNNORMALIZED"):
            if (k == "MAXALLPLANETSINCOMEUNNORMALIZED" || k == "MAXOWNEDPLANETSINCOMEUNNORMALIZED") {
                const bool all = k == "MAXALLPLANETSINCOMEUNNORMALIZED";
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    v = 0.0;
                    if (!all) {
                        for_each_owned(pl, [&](size_t p) { v += potential_income(p); });
                    } else {
                        for (size_t p = 0; p < planets.size(); ++p) {
                            if (!planets[p].is_planet) continue;
                            v += potential_income(p);
                        }
                    }
                    return true;
                }, out);
            }
            break;
        case token_key_hash("MAINTENANCE"):
        case token_key_hash("MAINTENANCEUNNORMALIZED"):
            if (k == "MAINTENANCE" || k == "MAINTENANCEUNNORMALIZED")
                return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                    if (!maintenance_unnormalized(pl, self, v)) return false;
                    if (k == "MAINTENANCE") {
                        const double g = gross_income(pl);
                        v = g == 0.0 ? 0.0 : v / g;
                    }
                    return true;
                }, out);
            break;
        case token_key_hash("TECHLEVEL"):
            if (k == "TECHLEVEL") return out = ps.tech_level, true;
            break;
        case token_key_hash("ISFACTION"):
            if (k == "ISFACTION") return is_faction(pl, params, out);
            break;
        case token_key_hash("ISDIFFICULTY"):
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
            break;
        case token_key_hash("CREDITSUNNORMALIZED"):
            if (k == "CREDITSUNNORMALIZED") {
                double c = 0.0;
                if (!ps.human && r.hooks_.ai_credits && r.hooks_.ai_credits(pl, c)) return out = c, true;
                return out = ps.account.credits, true;
            }
            break;
        case token_key_hash("HASUNIT"):
            if (k == "HASUNIT")
                return cached(token_spec(TokenScope::Player, "HASUNIT"), true, pl, params, [&](double& v) {
                    const ParamResolvedRef pr_ref = param_resolved(params);
                    const ParamResolved& pr = *pr_ref;
                    if (!pr.has_type) return false;
                    auto n = static_cast<int32_t>(pr.count);
                    if (!pr.type_ids_sorted.empty()) {
                        player_objects_until(pl, [&](ObjectHandle u) {
                            const uint32_t t = static_cast<uint32_t>(st.type(u));
                            if (pr.has_type_match(t)) --n;
                            if (n > 0 && t < rules.types.size())
                                for (const uint32_t m : rules.types[t].company_units)
                                    if (pr.has_type_match(m)) {
                                        --n;
                                        if (n <= 0) break;
                                    }
                            return n > 0;
                        });
                        if (n > 0 && !(pr.only_complete > 0.0))
                            for (const gal::PlanetState& q : planets) {
                                if (n <= 0) break;
                                for (const auto& queue : q.queue) {
                                    if (n <= 0) break;
                                    for (const gal::BuildEntry& e : queue)
                                        if (e.player == pl && pr.has_type_match(e.type)) {
                                            --n;
                                            if (n <= 0) break;
                                        }
                                }
                            }
                    }
                    v = b2d(n <= 0);
                    return true;
                }, out);
            break;
        case token_key_hash("ACTIVEGOALS"):
            if (k == "ACTIVEGOALS") {
                const Param* cat = nullptr;
                int32_t n_cat = 0;
                for (const Param& p : params)
                    if (ai_iequal(p.name, "Parameter_Category")) {
                        cat = &p;
                        ++n_cat;
                    }
                if (n_cat != 1 || !r.hooks_.active_goals) return false;
                const std::vector<std::string_view> names = param_texts(std::span<const Param>(cat, 1), "Parameter_Category");
                if (names.size() != 1) return false;
                int32_t n = 0;
                if (!r.hooks_.active_goals(pl, names[0], n)) return false;
                return out = static_cast<double>(n), true;
            }
            break;
        case token_key_hash("STORYTRIGGER"):
            if (k == "STORYTRIGGER") {
                const std::vector<std::string_view> n = param_texts(params, "Parameter_Name");
                if (n.empty()) return false;
                return out = b2d(r.hooks_.story_flag && r.hooks_.story_flag(pl, n[0], -1)), true;
            }
            break;
        case token_key_hash("TIMESINCESPACEDEFENDER"):
        case token_key_hash("TIMESINCESPACEATTACKER"):
        case token_key_hash("TIMESINCEGROUNDDEFENDER"):
        case token_key_hash("TIMESINCEGROUNDATTACKER"):
            if (k == "TIMESINCESPACEDEFENDER" || k == "TIMESINCESPACEATTACKER" || k == "TIMESINCEGROUNDDEFENDER" ||
                k == "TIMESINCEGROUNDATTACKER") {
                const int which = k == "TIMESINCESPACEDEFENDER" ? 0 : k == "TIMESINCESPACEATTACKER" ? 1 : k == "TIMESINCEGROUNDDEFENDER" ? 2 : 3;
                const int32_t s = r.player_stamp(which, pl);
                out = s < 0 ? static_cast<double>(1.0e18f) : static_cast<double>(r.logic_frame_ - s) / static_cast<double>(kAiFps);
                return true;
            }
            break;
        case token_key_hash("BUDGETALLOCATION"):
            if (k == "BUDGETALLOCATION") {
                if (!self) return false;
                return cached(token_spec(TokenScope::Player, "BUDGETALLOCATION"), true, pl, params, [&](double& v) {
                    return r.hooks_.budget_weight && r.hooks_.budget_weight(pl, budget_key(params), v);
                }, out);
            }
            break;
        default: break;
    }
    return no_path();  // other player tokens are not registered here
}

}  // namespace alamo::ai
