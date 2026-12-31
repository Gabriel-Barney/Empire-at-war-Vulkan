#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

// P4 ai: BlackMarketAbilitiesAvailable 0x65c280 / BlackMarketMinimumAbilityPrice 0x65e5e0 (AI_GALACTIC_TOKENS rows,
// P4_SIM_SYSTEMS §1.7) [H unless marked].
bool GalacticSimTokenResolver::Impl::black_market(size_t p, std::span<const Param> params, bool available, double& v) const {
    const uint32_t fac = param_resolved(params)->first_faction;
    if (fac == gal::kNoIndex) return false;  // faction parameter absent / unknown [H]
    int32_t buyer = -1;
    for (size_t i = 0; i < players.size() && buyer < 0; ++i)
        if (players[i].faction == fac) buyer = static_cast<int32_t>(i);
    const gal::PlanetState& ps = planets[p];
    const gal::SpecialRules& sp = rules.special;
    const uint32_t owner_fac = valid_player(ps.owner) ? players[static_cast<size_t>(ps.owner)].faction : gal::kNoIndex;
    const double modifier = static_cast<double>(sp.type(ps.type).black_market_modifier);
    constexpr int8_t kCorruptionBlackMarket = 6;  // Corruption_Black_Market
    bool any = false;
    double best = kNever;
    for (uint32_t i = 0; i < sp.items.size(); ++i) {
        const gal::BlackMarketItemDef& it = sp.items[i];
        if (it.faction != gal::kNoIndex && it.faction != owner_fac) continue;
        if (buyer >= 0 && sim.bm_has_item(buyer, i)) continue;
        any = true;
        float u = 1.0f;
        if (it.faction != gal::kNoIndex)
            for (size_t q = 0; q < players.size(); ++q)
                if (players[q].faction == it.faction && sim.player_tech(static_cast<int32_t>(q)) < it.tech_level) {
                    u = it.uncommon_price_multiplier;
                    break;
                }
        best = std::min(best, static_cast<double>(static_cast<float>(it.base_cost) * u));
    }
    if (available) {
        v = b2d(ps.corruption == kCorruptionBlackMarket && any);
        return true;
    }
    v = best + modifier;
    return true;
}

bool GalacticSimTokenResolver::Impl::has_structure(size_t p, std::span<const Param> params, bool count, double& out) const {
    if (params.empty()) return false;
    const uint32_t puid = uid_for(params);
    const uint64_t pset = set_id_for(params);
    ParamResolvedRef pr_cached;
    bool have_pr = false;
    if (puid != 0) {
        pr_cached = param_resolved(params, puid, pset);
        have_pr = true;
        if (!pr_cached->has_type) return false;
    } else if (!has_param(params, "Parameter_Type")) {
        return false;
    }
    return cached(count ? token_spec(TokenScope::Target, "STRUCTURECOUNT") : token_spec(TokenScope::Target, "HASSTRUCTURE"), true,
                  static_cast<int32_t>(p), params, [&](double& v) {
        ParamResolvedRef pr_local;
        if (!have_pr) pr_local = param_resolved(params, puid, pset);  // on a miss only
        const ParamResolved& pr = have_pr ? *pr_cached : *pr_local;
        int32_t n = 0;
        if (!pr.type_ids_sorted.empty()) {
            struct PlanetStructCache {
                const gal::GalacticSim* sim = nullptr;
                int64_t frame = -1;
                uint64_t store_stamp = ~uint64_t{0};
                uint64_t meta_gen = ~uint64_t{0};
                size_t planet = ~size_t{0};
                std::vector<uint32_t> complete;
                std::vector<uint32_t> q_head;
                std::vector<uint32_t> q_rest;
            };
            thread_local PlanetStructCache pc;
            const int64_t fr = sim.frame();
            const uint64_t ss = st.stamp();
            const uint64_t mg = sim.galaxy_meta_gen();
            if (pc.sim != &sim || pc.frame != fr || pc.store_stamp != ss || pc.meta_gen != mg || pc.planet != p) {
                pc.sim = &sim;
                pc.frame = fr;
                pc.store_stamp = ss;
                pc.meta_gen = mg;
                pc.planet = p;
                pc.complete.clear();
                pc.q_head.clear();
                pc.q_rest.clear();
                const gal::PlanetState& ps = planets[p];
                for (const ObjectHandle s : ps.structures)
                    if (st.alive(s)) pc.complete.push_back(static_cast<uint32_t>(st.type(s)));
                if (ps.starbase && st.alive(ps.starbase))
                    pc.complete.push_back(static_cast<uint32_t>(st.type(ps.starbase)));
                for (const auto& q : ps.queue) {
                    if (q.empty()) continue;
                    pc.q_head.push_back(q[0].type);
                    for (size_t i = 1; i < q.size(); ++i) pc.q_rest.push_back(q[i].type);
                }
            }
            if (pr.type_ids_sorted.size() == 1) {
                const uint32_t want = pr.type_ids_sorted[0];
                for (const uint32_t t : pc.complete)
                    if (t == want) {
                        ++n;
                        if (!count) break;
                    }
                if ((count || n == 0) && pr.only_complete != 1.0) {
                    for (const uint32_t t : pc.q_head)
                        if (t == want) {
                            ++n;
                            if (!count) break;
                        }
                    if (count) {
                        for (const uint32_t t : pc.q_rest)
                            if (t == want) ++n;
                    }
                }
            } else {
                for (const uint32_t t : pc.complete)
                    if (pr.has_type_match(t)) {
                        ++n;
                        if (!count) break;
                    }
                if ((count || n == 0) && pr.only_complete != 1.0) {
                    for (const uint32_t t : pc.q_head)
                        if (pr.has_type_match(t)) {
                            ++n;
                            if (!count) break;
                        }
                    if (count) {
                        for (const uint32_t t : pc.q_rest)
                            if (pr.has_type_match(t)) ++n;
                    }
                }
            }
        }
        v = count ? static_cast<double>(n) : b2d(n > 0);
        return true;
    }, out);
}

bool GalacticSimTokenResolver::Impl::resolve_target(size_t p, std::string_view k, std::span<const Param> params, double& out, uint32_t k_hash) const {
    const gal::PlanetState& ps = planets[p];
    const auto ip = static_cast<int32_t>(p);
    if (k.size() > 11 && k[0] == 'E' && k.starts_with("ENEMYFORCE."))
        return resolve_force(p, true, k.substr(11), params, out);
    if (k.size() > 14 && k[0] == 'F' && k.starts_with("FRIENDLYFORCE."))
        return resolve_force(p, false, k.substr(14), params, out);
    const gal::EconomyConstants& gc = rules.constants;
    const uint32_t kh = k_hash != 0 ? k_hash : token_key_hash(k);
    switch (kh) {
        case token_key_hash("TARGETPOLITICALCONTROL"):
            if (k == "TARGETPOLITICALCONTROL") {
                const double v = static_cast<double>(static_cast<int32_t>(std::fabs(ps.control))) / gc_int(gc.max_political_control);
                out = political_player(p) != ctx.self ? -v : v;
                return true;
            }
            break;
        case token_key_hash("TARGETPLAYERID"):
            if (k == "TARGETPLAYERID") return out = political_player(p), true;
            break;
        case token_key_hash("ISBUILDING"):
            if (k == "ISBUILDING")
                return out = b2d(ps.owner == ctx.self && valid_player(ctx.self) && (!ps.queue[0].empty() || !ps.queue[1].empty())), true;
            break;
        case token_key_hash("ISHUMANCONTROLLED"):
            if (k == "ISHUMANCONTROLLED")
                return out = b2d(valid_player(ps.owner) && players[static_cast<size_t>(ps.owner)].human), true;
            break;
        case token_key_hash("STARBASELEVEL"):
            if (k == "STARBASELEVEL") return out = ps.starbase_level / gc_int(gc.max_starbase_level), true;
            break;
        case token_key_hash("STARBASELEVELUNNORMALIZED"):
            if (k == "STARBASELEVELUNNORMALIZED") return out = ps.starbase_level, true;
            break;
        case token_key_hash("GROUNDBASELEVEL"):
            if (k == "GROUNDBASELEVEL") return out = sim.ground_base_level(static_cast<PlanetIndex>(p)) / gc_int(gc.max_groundbase_level), true;
            break;
        case token_key_hash("GROUNDBASELEVELUNNORMALIZED"):
            if (k == "GROUNDBASELEVELUNNORMALIZED") return out = sim.ground_base_level(static_cast<PlanetIndex>(p)), true;
            break;
        case token_key_hash("MAXSTARBASELEVEL"):
            if (k == "MAXSTARBASELEVEL") return out = max_space_base(p) / gc_int(gc.max_starbase_level), true;
            break;
        case token_key_hash("MAXSTARBASELEVELUNNORMALIZED"):
            if (k == "MAXSTARBASELEVELUNNORMALIZED") return out = max_space_base(p), true;
            break;
        case token_key_hash("MAXGROUNDBASELEVEL"):
            if (k == "MAXGROUNDBASELEVEL") return out = std::min(5, max_ground_base(p)) / gc_int(gc.max_groundbase_level), true;
            break;
        case token_key_hash("MAXGROUNDBASELEVELUNNORMALIZED"):
            if (k == "MAXGROUNDBASELEVELUNNORMALIZED") return out = std::min(5, max_ground_base(p)), true;
            break;
        case token_key_hash("MAXSTRUCTURESLOTS"):
            if (k == "MAXSTRUCTURESLOTS") {
                if (gc.max_special_structures == 0) return false;
                return out = max_ground_base(p) / gc_int(gc.max_special_structures), true;
            }
            break;
        case token_key_hash("MAXSTRUCTURESLOTSUNNORMALIZED"):
            if (k == "MAXSTRUCTURESLOTSUNNORMALIZED") return out = max_ground_base(p), true;
            break;
        case token_key_hash("OPENSTRUCTURESLOTS"):
            if (k == "OPENSTRUCTURESLOTS")
                return cached(token_spec(TokenScope::Target, "OPENSTRUCTURESLOTS"), true, ip, params, [&](double& v) {
                    const int32_t total = max_ground_base(p);
                    const int32_t used = galactic_ai_ground_slots_used(sim, static_cast<PlanetIndex>(p));
                    v = total <= 0 ? 0.0 : 1.0 - static_cast<double>(used) / static_cast<double>(total);
                    return true;
                }, out);
            break;
        case token_key_hash("OPENSTRUCTURESLOTSUNNORMALIZED"):
            if (k == "OPENSTRUCTURESLOTSUNNORMALIZED")
                return out = max_ground_base(p) - galactic_ai_ground_slots_used(sim, static_cast<PlanetIndex>(p)), true;
            break;
        case token_key_hash("OPENGROUNDCOMPANYSLOTS"):
            if (k == "OPENGROUNDCOMPANYSLOTS")
                return cached(token_spec(TokenScope::Target, "OPENGROUNDCOMPANYSLOTS"), true, ip, params, [&](double& v) {
                    v = static_cast<double>(gc.max_ground_forces_on_planet) - static_cast<double>(ps.surface.size());
                    return true;
                }, out);
            break;
        case token_key_hash("BASEINCOME"):
        case token_key_hash("BASEINCOMENBTP"):
            if (k == "BASEINCOME" || k == "BASEINCOMENBTP")
                return cached_path(TokenScope::Target, k, true, ip, params, [&](double& v) {
                    const int32_t group = political_player(p);
                    double mx = 0.0;
                    if (k == "BASEINCOMENBTP" && valid_player(group)) {
                        for_each_owned(group, [&](size_t i) { mx = std::max(mx, static_cast<double>(planets[i].base_value)); });
                    } else {
                        for (size_t i = 0; i < planets.size(); ++i)
                            if (planets[i].is_planet && (k == "BASEINCOME" || political_player(i) == group))
                                mx = std::max(mx, static_cast<double>(planets[i].base_value));
                    }
                    v = mx <= 0.0 ? 0.0 : std::clamp(static_cast<double>(ps.base_value) / mx, 0.0, 1.0);
                    return true;
                }, out);
            break;
        case token_key_hash("INCOMEUNNORMALIZED"):
            if (k == "INCOMEUNNORMALIZED")
                return cached(token_spec(TokenScope::Target, "INCOMEUNNORMALIZED"), true, ip, params, [&](double& v) {
                    v = planet_income(p);
                    return true;
                }, out);
            break;
        case token_key_hash("TRADEROUTES"):
            if (k == "TRADEROUTES")
                return cached(token_spec(TokenScope::Target, "TRADEROUTES"), true, ip, params, [&](double& v) {
                    double mx = 0.0;
                    for (const gal::PlanetState& q : planets)
                        if (q.is_planet) mx = std::max(mx, static_cast<double>(q.links.size()));
                    v = ps.links.empty() || mx <= 0.0 ? 0.0 : static_cast<double>(ps.links.size()) / mx;
                    return true;
                }, out);
            break;
        case token_key_hash("ACTIVETRADEROUTES"):
            if (k == "ACTIVETRADEROUTES")
                return cached(token_spec(TokenScope::Target, "ACTIVETRADEROUTES"), true, ip, params, [&](double& v) {
                    if (ps.links.empty()) {
                        v = 0.0;
                        return true;
                    }
                    int32_t friendly = 0;
                    const GalaxyMap& m = sim.map();
                    for (const uint32_t rt : ps.links) {
                        const PlanetIndex nb = m.routes.point_a[rt] == p ? m.routes.point_b[rt] : m.routes.point_a[rt];
                        const int32_t o = nb < planets.size() ? planets[nb].owner : -1;
                        if (valid_player(o) && valid_player(ps.owner) &&
                            (o == ps.owner || (!sim.is_hostile(o, ps.owner) && !neutral(o) && !neutral(ps.owner))))
                            ++friendly;
                    }
                    v = static_cast<double>(friendly) / static_cast<double>(ps.links.size());
                    return true;
                }, out);
            break;
        case token_key_hash("CONNECTSISOLATEDPLANETSBYFORCE"):
        case token_key_hash("CONNECTSISOLATEDPLANETSBYLENGTH"):
        case token_key_hash("CONNECTSLARGESTISLANDS"):
            if (k == "CONNECTSISOLATEDPLANETSBYFORCE" || k == "CONNECTSISOLATEDPLANETSBYLENGTH" || k == "CONNECTSLARGESTISLANDS") {
                const bool want_largest = k == "CONNECTSLARGESTISLANDS";
                out = b2d(with_islands(ctx.self, [p, want_largest](const Islands& is) {
                    return want_largest ? is.largest[p] != 0 : is.connects[p] != 0;
                }));
                return true;
            }
            break;
        case token_key_hash("FRIENDLYINTERNALCONNECTIVITY"):
        case token_key_hash("FRIENDLYEXTERNALCONNECTIVITY"):
        case token_key_hash("ENEMYINTERNALCONNECTIVITY"):
        case token_key_hash("ENEMYEXTERNALCONNECTIVITY"):
            if (k == "FRIENDLYINTERNALCONNECTIVITY" || k == "FRIENDLYEXTERNALCONNECTIVITY" || k == "ENEMYINTERNALCONNECTIVITY" ||
                k == "ENEMYEXTERNALCONNECTIVITY")
                return cached_path(TokenScope::Target, k, true, ip, params, [&](double& v) {
                    const bool internal = k.find("INTERNAL") != std::string_view::npos;
                    v = 0.0;
                    if (k[0] == 'F') {
                        v = std::max(0.0, connectivity_at(ctx.self, internal, p));
                        return true;
                    }
                    for (size_t q = 0; q < players.size(); ++q)
                        if (!friendly_to(ctx.self, static_cast<int32_t>(q)))
                            v = std::max(v, connectivity_at(static_cast<int32_t>(q), internal, p));
                    return true;
                }, out);
            break;
        case token_key_hash("DISTANCETONEARESTFRIENDLY"):
            if (k == "DISTANCETONEARESTFRIENDLY")
                return cached(token_spec(TokenScope::Target, "DISTANCETONEARESTFRIENDLY"), true, ip, params, [&](double& v) {
                    // FoC 0x65bd10 tests the candidate owner's relation to Self, including neutral planets and the target.
                    const double radius = sim.map().max_fleet_move_distance;
                    if (radius == 0.0 || !valid_player(ctx.self)) return false;
                    double nearest = -1.0;
                    for (const auto& candidate : planets) {
                        if (!candidate.is_planet) continue;
                        const int32_t owner = valid_player(candidate.owner) ? candidate.owner : sim.neutral_player();
                        if (sim.is_hostile(owner, ctx.self)) continue;
                        const float dx = candidate.position.x - ps.position.x;
                        const float dy = candidate.position.y - ps.position.y;
                        const float dz = candidate.position.z - ps.position.z;
                        const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
                        if (nearest < 0.0 || d < nearest) nearest = d;
                    }
                    v = std::clamp(nearest / radius, 0.0, 1.0);
                    return true;
                }, out);
            break;
        case token_key_hash("ISCONNECTEDTO"):
            if (k == "ISCONNECTEDTO")
                return cached(token_spec(TokenScope::Target, "ISCONNECTEDTO"), true, ip, params, [&](double& v) {
                    const ParamResolvedRef pr_ref = param_resolved(params);
                    const ParamResolved& pr = *pr_ref;
                    if (pr.type_ids_ordered.empty() && !pr.has_faction) {
                        v = 0.0;
                        return true;
                    }
                    const double a = pr.attenuator;
                    double best = 0.0;
                    for (const uint32_t n : r.neighbours_[p]) {
                        bool match = !pr.type_ids_sorted.empty() && planets[n].type < rules.types.size() &&
                                     pr.has_type_match(planets[n].type);
                        if (!match && pr.has_faction) {
                            const int32_t own = planets[n].owner;
                            const uint32_t f = valid_player(own) ? players[static_cast<size_t>(own)].faction : gal::kNoIndex;
                            match = pr.has_faction_id(f);
                        }
                        if (!match) continue;
                        if (a <= 0.0) {
                            v = 1.0;
                            return true;
                        }
                        const double d = trade_linked(p, n) ? 0.0 : distance(p, n);
                        best = std::max(best, 1.0 - d / fleet_distance(sim) * a);
                    }
                    v = best;
                    return true;
                }, out);
            break;
        case token_key_hash("ISFACTION"):
        case token_key_hash("OWNER.ISFACTION"):
            if (k == "ISFACTION" || k == "OWNER.ISFACTION") return is_faction(ps.owner, params, out);
            break;
        case token_key_hash("HASSTARBASEOFLEVEL"):
            if (k == "HASSTARBASEOFLEVEL") return has_base_of_level(p, false, params, out);
            break;
        case token_key_hash("HASGROUNDBASEOFLEVEL"):
            if (k == "HASGROUNDBASEOFLEVEL") return has_base_of_level(p, true, params, out);
            break;
        case token_key_hash("HASSTRUCTURE"):
            if (k == "HASSTRUCTURE") return has_structure(p, params, false, out);
            break;
        case token_key_hash("STRUCTURECOUNT"):
            if (k == "STRUCTURECOUNT") return has_structure(p, params, true, out);
            break;
        case token_key_hash("HASCREDITSIPHON"):
            if (k == "HASCREDITSIPHON") return out = b2d(ps.siphon_player >= 0), true;
            break;
        case token_key_hash("ISSURFACEACCESSIBLE"):
            if (k == "ISSURFACEACCESSIBLE") return out = b2d(sim.surface_accessible(static_cast<PlanetIndex>(p))), true;
            break;
        case token_key_hash("ISCORRUPTED"):
            if (k == "ISCORRUPTED")
                return cached(token_spec(TokenScope::Target, "ISCORRUPTED"), true, ip, params, [&](double& v) {
                    v = b2d(ps.corruption != gal::kCorruptionNone);
                    return true;
                }, out);
            break;
        case token_key_hash("ISCONNECTEDTOCORRUPTION"):
            if (k == "ISCONNECTEDTOCORRUPTION")
                return cached(token_spec(TokenScope::Target, "ISCONNECTEDTOCORRUPTION"), true, ip, params, [&](double& v) {
                    bool any = false;
                    for (const uint32_t n : r.neighbours_[p])
                        if (planets[n].corruption != gal::kCorruptionNone) {
                            any = true;
                            break;
                        }
                    v = b2d(any);
                    return true;
                }, out);
            break;
        case token_key_hash("ISCORRUPTIONTRANSITIONACTIVE"):
            if (k == "ISCORRUPTIONTRANSITIONACTIVE")
                return cached(token_spec(TokenScope::Target, "ISCORRUPTIONTRANSITIONACTIVE"), true, ip, params, [&](double& v) {
                    v = b2d(sim.corruption_transition_active(static_cast<PlanetIndex>(p)));
                    return true;
                }, out);
            break;
        case token_key_hash("TIMESINCECORRUPTIONCHANGE"):
            if (k == "TIMESINCECORRUPTIONCHANGE")
                return out = galactic_ai_time_since_corruption_change(r.frame_, r.stamp_corruption_[p]), true;
            break;
        case token_key_hash("RETAINSRESIDUALINFLUENCE"):
            if (k == "RETAINSRESIDUALINFLUENCE")
                return out = b2d(ps.type >= r.types_.size() || r.types_[ps.type].retains_residual_influence), true;
            break;
        case token_key_hash("TIMESINCESPACECONFLICT"):
            if (k == "TIMESINCESPACECONFLICT") return out = galactic_ai_time_since_stamp(r.frame_, r.stamp_space_[p]), true;
            break;
        case token_key_hash("TIMESINCEGROUNDCONFLICT"):
            if (k == "TIMESINCEGROUNDCONFLICT") return out = galactic_ai_time_since_stamp(r.frame_, r.stamp_ground_[p]), true;
            break;
        case token_key_hash("TIMESINCECONVERSION"):
            if (k == "TIMESINCECONVERSION") return out = galactic_ai_time_since_stamp(r.frame_, r.stamp_conversion_[p]), true;
            break;
        case token_key_hash("MARKUP"):
            if (k == "MARKUP") return out = r.hooks_.markup ? r.hooks_.markup(ctx.self, ip) : 0.0, true;
            break;
        case token_key_hash("STORYTRIGGER"):
            if (k == "STORYTRIGGER") {
                const std::vector<std::string_view> n = param_texts(params, "Parameter_Name");
                if (n.empty()) return false;
                const auto loc = static_cast<int32_t>(sim.store().id(ps.object));
                return out = b2d(r.hooks_.story_flag && r.hooks_.story_flag(ctx.self, n[0], loc)), true;
            }
            break;
        case token_key_hash("HASINDIGENOUSUNITS"):
            if (k == "HASINDIGENOUSUNITS") {
                const ParamResolvedRef pr_ref = param_resolved(params);
                const ParamResolved& pr = *pr_ref;
                const std::vector<SpawnMember>* list = ps.type < r.types_.size() ? &r.types_[ps.type].indigenous_power : nullptr;
                const bool hit = list != nullptr &&
                                 (pr.type_ids_ordered.empty()
                                      ? !list->empty()
                                      : std::any_of(list->begin(), list->end(),
                                                    [&](const SpawnMember& m) { return pr.has_type_match(m.type); }));
                return out = b2d(hit), true;
            }
            break;
        case token_key_hash("HINTS.CHOKEPOINT"):
        case token_key_hash("HINTS.OFFENSEDELAYGROUND"):
        case token_key_hash("HINTS.OFFENSEDELAYSPACE"):
        case token_key_hash("HINTS.PRIORITYTARGET"):
            if (k.starts_with("HINTS.")) {
                const std::string_view sub = k.substr(6);
                for (const std::string_view h : kGalacticHints)
                    if (sub == h) {
                        out = 0.0;
                        return !r.hooks_.hint || r.hooks_.hint(ctx.self, ip, h, out) ? true : no_path();
                    }
            }
            break;
        case token_key_hash("TYPE.TOKEN"):
            if (k == "TYPE.TOKEN") return out = static_cast<double>(ps.type), true;
            break;
        case token_key_hash("TYPE.ISTYPE"):
            if (k == "TYPE.ISTYPE") {
                if (ps.type >= rules.types.size()) return false;
                const ParamResolvedRef pr_ref = param_resolved(params);
                return out = b2d(pr_ref->has_type_match(ps.type)), true;
            }
            break;
        case token_key_hash("BLACKMARKETABILITIESAVAILABLE"):
        case token_key_hash("BLACKMARKETMINIMUMABILITYPRICE"):
            if (k == "BLACKMARKETABILITIESAVAILABLE" || k == "BLACKMARKETMINIMUMABILITYPRICE") {
                const bool avail = k == "BLACKMARKETABILITIESAVAILABLE";
                return cached_path(TokenScope::Target, k, true, ip, params,
                                   [&](double& v) { return black_market(p, params, avail, v); }, out);
            }
            break;
        case token_key_hash("BLACKMARKETPRICEMODIFIER"):
            if (k == "BLACKMARKETPRICEMODIFIER")
                return cached(token_spec(TokenScope::Target, "BLACKMARKETPRICEMODIFIER"), true, ip, params, [&](double& v) {
                    v = static_cast<double>(rules.special.type(ps.type).black_market_modifier);
                    return true;
                }, out);
            break;
        case token_key_hash("OWNER.TIMESINCESPACEDEFENDER"):
        case token_key_hash("OWNER.TIMESINCESPACEATTACKER"):
        case token_key_hash("OWNER.TIMESINCEGROUNDDEFENDER"):
        case token_key_hash("OWNER.TIMESINCEGROUNDATTACKER"):
        case token_key_hash("OWNER.BUDGETALLOCATION"):
            if (k.starts_with("OWNER.")) {
                const std::string_view sub = k.substr(6);
                if (sub == "TIMESINCESPACEDEFENDER" || sub == "TIMESINCESPACEATTACKER" || sub == "TIMESINCEGROUNDDEFENDER" ||
                    sub == "TIMESINCEGROUNDATTACKER" || sub == "BUDGETALLOCATION")
                    return resolve_player(ps.owner, sub, params, out);
            }
            break;
        default: break;
    }
    return no_path();  // IsContestable, HasBuiltObject, Force, TimeLastSeen*, ... are not registered
}

}  // namespace alamo::ai
