#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

GalacticSimTokenResolver::Impl::PlanetForceSummary GalacticSimTokenResolver::Impl::planet_force_summary(size_t p) const {
    auto& fm = r.fmemo_;
    const int64_t fr = sim.frame();
    const uint64_t ss = st.stamp();
    const uint64_t mg = sim.galaxy_meta_gen();
    const uint64_t fg = sim.galaxy_force_gen();
    const objects::EnumConverter* cats = r.categories_;
    const bool need_lock = r.cache_.locking_needed();
    const auto guard_ok = [&] {
        return fm.force_frame == fr && fm.force_store_stamp == ss && fm.force_meta_gen == mg && fm.force_gen == fg &&
               fm.force_categories == cats;
    };
    {
        std::shared_lock<std::shared_mutex> lock(fm.force_mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (guard_ok() && p < fm.planet_force_cache.size() && fm.planet_force_cache[p].ready)
            return fm.planet_force_cache[p];
    }
    PlanetForceSummary out;
    const gal::PlanetState& ps = planets[p];
    // Space: stationary orbiting fleets, then starbase per-tech members + special/orbital structures.
    int32_t fl_owner = -1;
    int32_t sp_owner = -1;
    double sp_power = 0.0;
    const auto fleets = sim.fleets();
    for (const uint32_t f : ps.orbit) {
        if (f >= fleets.size()) continue;
        const gal::FleetState& fl = fleets[f];
        if (!fl.alive || fl.moving || !valid_player(fl.owner)) continue;
        // HasSpaceForce skips hidden fleets (0x6d9f80). SpaceTotalUnnormalized still counts their members.
        if (!sim.hidden(fl.object)) {
            if (fl_owner == -1) fl_owner = fl.owner;
            else if (fl_owner != fl.owner) fl_owner = -2;
        }
        if (sp_owner == -1) sp_owner = fl.owner;
        else if (sp_owner != fl.owner) sp_owner = -2;
        if (sp_owner >= 0) {
            for (const ObjectHandle u : fl.contents) {
                if (!st.alive(u)) continue;
                const uint32_t t = static_cast<uint32_t>(st.type(u));
                if (type_mask(t) != 0) sp_power += power(t);
                sp_power += galactic_ai_member_force(sim, r.types_, t, fl.owner, kAllCategories);
            }
        }
    }
    if (sp_owner != -2 && valid_player(ps.owner)) {
        const bool same_owner = sp_owner == -1 || sp_owner == ps.owner;
        double acc = sp_owner == ps.owner ? sp_power : 0.0;
        const double before = acc;
        if (ps.starbase && st.alive(ps.starbase) && valid_player(st.owner(ps.starbase)))
            acc += galactic_ai_member_force(sim, r.types_, static_cast<uint32_t>(st.type(ps.starbase)),
                                            st.owner(ps.starbase), kAllCategories);
        uint64_t cap_bit = 0;
        bool cap_ready = false;
        for (const bool orbital : {false, true})
            for (const ObjectHandle s : ps.structures) {
                if (!st.alive(s)) continue;
                const uint32_t t = static_cast<uint32_t>(st.type(s));
                if (t >= rules.types.size() || gal::is_orbital_structure_type(rules.types[t]) != orbital) continue;
                if (!orbital && !(t < r.types_.size() && r.types_[t].special_weapon_space)) continue;
                uint64_t sm = t < r.types_.size() ? r.types_[t].garrison_mask : 0u;
                if (sm == 0) {
                    if (!cap_ready) {
                        cap_bit = ai_category_bit("Capital", cats);
                        cap_ready = true;
                    }
                    sm = cap_bit;
                }
                if (sm != 0) acc += power(t);
            }
        if (acc != before) {
            if (same_owner) {
                sp_owner = ps.owner;
                sp_power = acc;
            } else {
                sp_owner = -2;
            }
        }
    }
    // Ground: live surface units, then ground-structure per-tech members (indigenous power added per-self at query).
    int32_t surf_owner = -1;
    int32_t gr_owner = -1;
    double gr_power = 0.0;
    for (const ObjectHandle u : ps.surface) {
        if (!st.alive(u)) continue;
        const int32_t o = st.owner(u);
        if (!valid_player(o)) continue;
        if (!sim.hidden(u)) {
            if (surf_owner == -1) surf_owner = o;
            else if (surf_owner != o) surf_owner = -2;
        }
        if (gr_owner == -1) gr_owner = o;
        else if (gr_owner != o) gr_owner = -2;
        if (gr_owner >= 0) {
            const uint32_t t = static_cast<uint32_t>(st.type(u));
            if (type_mask(t) != 0) gr_power += power(t);
        }
    }
    if (gr_owner != -2 && valid_player(ps.owner) && !ps.structures.empty()) {
        const bool same_owner = gr_owner == -1 || gr_owner == ps.owner;
        double acc = gr_owner == ps.owner ? gr_power : 0.0;
        const double before = acc;
        for (const ObjectHandle s : ps.structures) {
            if (!st.alive(s)) continue;
            const uint32_t t = static_cast<uint32_t>(st.type(s));
            if (t < rules.types.size() && gal::is_orbital_structure_type(rules.types[t])) continue;
            acc += galactic_ai_member_force(sim, r.types_, t, st.owner(s), kAllCategories);
        }
        if (acc != before) {
            if (same_owner) {
                gr_owner = ps.owner;
                gr_power = acc;
            } else {
                gr_owner = -2;
            }
        }
    }
    out.space_owner = sp_owner;
    out.ground_owner = gr_owner;
    out.space_fleet_owner = fl_owner;
    out.surface_owner = surf_owner;
    out.space_power = sp_power;
    out.ground_power = gr_power;
    out.ready = 1;
    {
        std::unique_lock<std::shared_mutex> lock(fm.force_mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (!guard_ok() || fm.planet_force_cache.size() != planets.size()) {
            fm.planet_force_cache.assign(planets.size(), PlanetForceSummary{});
            fm.force_frame = fr;
            fm.force_store_stamp = ss;
            fm.force_meta_gen = mg;
            fm.force_gen = fg;
            fm.force_categories = cats;
        }
        if (p < fm.planet_force_cache.size()) fm.planet_force_cache[p] = out;
    }
    return out;
}

double GalacticSimTokenResolver::Impl::force_raw(size_t p, bool enemy, bool space, uint64_t cat) const {
    if (cat != kAllCategories)
        return galactic_ai_planet_force(sim, r.types_, static_cast<PlanetIndex>(p), ctx.self, enemy, space, cat, r.categories_);
    const PlanetForceSummary s = planet_force_summary(p);
    if (space) {
        if (s.space_owner == -1) return 0.0;
        if (s.space_owner >= 0) return side(enemy, s.space_owner) ? s.space_power : 0.0;
        return galactic_ai_planet_force(sim, r.types_, static_cast<PlanetIndex>(p), ctx.self, enemy, true, cat, r.categories_);
    }
    if (s.ground_owner == -1) return 0.0;
    if (s.ground_owner >= 0) {
        if (!side(enemy, s.ground_owner)) return 0.0;
        double sum = s.ground_power;
        const gal::PlanetState& ps = planets[p];
        if (enemy && sum > 0.0 && ps.type < r.types_.size() && valid_player(ctx.self)) {
            for (const SpawnMember& e : r.types_[ps.type].indigenous_power) {
                bool hostile = false;
                for (int32_t q = 0; q < static_cast<int32_t>(players.size()) && !hostile; ++q)
                    hostile = sim.is_hostile(ctx.self, q) && sim.type_affiliated(e.type, q);
                if (hostile) sum += static_cast<double>(e.count);
            }
        }
        return sum;
    }
    return galactic_ai_planet_force(sim, r.types_, static_cast<PlanetIndex>(p), ctx.self, enemy, false, cat, r.categories_);
}

bool GalacticSimTokenResolver::Impl::resolve_force(size_t p, bool enemy, std::string_view k, std::span<const Param> params, double& out) const {
    auto opposite_total = [&](bool space, double& v) {
        double a = 0.0, b = 0.0;
        if (!game_force(enemy, space, false, a) || !game_force(!enemy, space, false, b)) return false;
        v = a + b;
        return true;
    };
    auto norm_total = [&](bool space, int mode) {
        return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
            double num = 0.0, den = 0.0;
            if (!force_unn(p, enemy, space, params, num)) return false;
            if (mode == 0) {
                if (!opposite_total(space, den)) return false;
            } else if (mode == 1) {
                if (!game_force(enemy, space, false, den)) return false;
            } else if (mode == 2) {
                if (!game_force(enemy, space, true, den)) return false;
            } else if (!force_unn(p, enemy, space, {}, den)) {
                return false;
            }
            v = normalise(num, den);
            return true;
        }, out);
    };
    auto nearby_total = [&](bool space) {
        return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
            double a = 1.0;  // Parameter_Attenuator default 1.0 (no attenuation) [H]
            param_number(params, "Parameter_Attenuator", a);
            double s = 0.0;
            auto add = [&](size_t n) {
                double x = 0.0;
                if (!force_unn(n, enemy, space, params, x)) return false;
                s += (1.0 - distance(p, n) / fleet_distance(sim) * (1.0 - a)) * x;
                return true;
            };
            if (!add(p)) return false;  // the force neighbour list includes the planet itself
            for (const uint32_t n : r.neighbours_[p])
                if (!add(n)) return false;
            double den = 0.0;
            if (!opposite_total(space, den)) return false;
            if (den == 0.0) {
                if (s != 0.0) return false;
                v = 0.0;
                return true;
            }
            v = s / den;
            return true;
        }, out);
    };
    auto has_nearby = [&](bool space) {
        return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
            double x = 0.0;
            if (!has_force(p, enemy, space, params, x)) return false;
            bool any = x > 0.0;
            for (const uint32_t n : r.neighbours_[p]) {
                if (any) break;
                if (!has_force(n, enemy, space, params, x)) return false;
                any = x > 0.0;
            }
            v = b2d(any);
            return true;
        }, out);
    };
    auto units_bitfield = [&](bool space) {
        return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
            const ParamResolvedRef pr_ref = param_resolved(params);
            const ParamResolved& pr = *pr_ref;
            const size_t n_types = std::min<size_t>(pr.type_ids_ordered.size(), 52);
            uint64_t bits = 0;
            auto mark = [&](uint32_t t) {
                if (t >= rules.types.size()) return;
                for (size_t i = 0; i < n_types; ++i)
                    if (pr.type_ids_ordered[i] == t) bits |= uint64_t{1} << i;
            };
            const gal::PlanetState& ps = planets[p];
            if (space) {
                for (const uint32_t f : ps.orbit)
                    if (f < sim.fleets().size() && sim.fleets()[f].alive && side(enemy, sim.fleets()[f].owner))
                        for (const ObjectHandle u : sim.fleets()[f].contents)
                            if (st.alive(u)) mark(static_cast<uint32_t>(st.type(u)));
            } else {
                for (const ObjectHandle u : ps.surface)
                    if (st.alive(u) && side(enemy, st.owner(u))) mark(static_cast<uint32_t>(st.type(u)));
            }
            v = static_cast<double>(bits);
            return true;
        }, out);
    };
    switch (token_key_hash(k)) {
        case token_key_hash("SPACETOTALUNNORMALIZED"):
            if (k == "SPACETOTALUNNORMALIZED") return force_unn(p, enemy, true, params, out);
            break;
        case token_key_hash("GROUNDTOTALUNNORMALIZED"):
            if (k == "GROUNDTOTALUNNORMALIZED") return force_unn(p, enemy, false, params, out);
            break;
        case token_key_hash("SPACETOTAL.TIMELASTSEEN"):
        case token_key_hash("SPACETOTAL.TIMELASTSEENUNNORMALIZED"):
        case token_key_hash("GROUNDTOTAL.TIMELASTSEEN"):
        case token_key_hash("GROUNDTOTAL.TIMELASTSEENUNNORMALIZED"):
            if (k == "SPACETOTAL.TIMELASTSEEN" || k == "SPACETOTAL.TIMELASTSEENUNNORMALIZED" ||
                k == "GROUNDTOTAL.TIMELASTSEEN" || k == "GROUNDTOTAL.TIMELASTSEENUNNORMALIZED")
                return out = 0.0, true;
            break;
        case token_key_hash("SPACETOTAL"):
            if (k == "SPACETOTAL") return norm_total(true, 0);
            break;
        case token_key_hash("SPACETOTALNBTD"):
            if (k == "SPACETOTALNBTD") return norm_total(true, 1);
            break;
        case token_key_hash("SPACETOTALNBPTM"):
            if (k == "SPACETOTALNBPTM") return norm_total(true, 2);
            break;
        case token_key_hash("SPACETOTALNBTT"):
            if (k == "SPACETOTALNBTT") return norm_total(true, 3);
            break;
        case token_key_hash("GROUNDTOTAL"):
            if (k == "GROUNDTOTAL") return norm_total(false, 0);
            break;
        case token_key_hash("GROUNDTOTALNBTD"):
            if (k == "GROUNDTOTALNBTD") return norm_total(false, 1);
            break;
        case token_key_hash("GROUNDTOTALNBPTM"):
            if (k == "GROUNDTOTALNBPTM") return norm_total(false, 2);
            break;
        case token_key_hash("GROUNDTOTALNBTT"):
            if (k == "GROUNDTOTALNBTT") return norm_total(false, 3);
            break;
        case token_key_hash("NEARBYSPACETOTAL"):
            if (k == "NEARBYSPACETOTAL") return nearby_total(true);
            break;
        case token_key_hash("NEARBYGROUNDTOTAL"):
            if (k == "NEARBYGROUNDTOTAL") return nearby_total(false);
            break;
        case token_key_hash("HASSPACEFORCE"):
            if (k == "HASSPACEFORCE") return has_force(p, enemy, true, params, out);
            break;
        case token_key_hash("HASGROUNDFORCE"):
            if (k == "HASGROUNDFORCE") return has_force(p, enemy, false, params, out);
            break;
        case token_key_hash("HASNEARBYSPACEFORCE"):
            if (k == "HASNEARBYSPACEFORCE") return has_nearby(true);
            break;
        case token_key_hash("HASNEARBYGROUNDFORCE"):
            if (k == "HASNEARBYGROUNDFORCE") return has_nearby(false);
            break;
        case token_key_hash("HASSPACEUNITSBITFIELD"):
            if (k == "HASSPACEUNITSBITFIELD") return units_bitfield(true);
            break;
        case token_key_hash("HASGROUNDUNITSBITFIELD"):
            if (k == "HASGROUNDUNITSBITFIELD") return units_bitfield(false);
            break;
        case token_key_hash("MAINTENANCEUNNORMALIZED"):
            if (k == "MAINTENANCEUNNORMALIZED") return force_maintenance_unn(p, enemy, params, out);
            break;
        case token_key_hash("MAINTENANCE"):
            if (k == "MAINTENANCE") return force_maintenance(p, enemy, params, out);
            break;
        case token_key_hash("STARBASETOTALUNNORMALIZED"):
            if (k == "STARBASETOTALUNNORMALIZED") {
                const gal::PlanetState& ps = planets[p];
                out = side(enemy, ps.owner) && ps.starbase && st.alive(ps.starbase) ? power(st.type(ps.starbase)) : 0.0;
                return true;
            }
            break;
        case token_key_hash("GROUNDBASETOTALUNNORMALIZED"):
            if (k == "GROUNDBASETOTALUNNORMALIZED") {
                const gal::PlanetState& ps = planets[p];
                out = 0.0;
                if (!side(enemy, ps.owner)) return true;
                double s = 0.0;
                for (const ObjectHandle u : ps.structures)
                    if (st.alive(u)) s += power(st.type(u));
                float records = 0.0f;
                for (const gal::PersistedBuiltObject& b : ps.built_objects)
                    if (b.type < rules.types.size() && type_mask(b.type) != 0) records += rules.types[b.type].ai_combat_power;
                out = s + static_cast<double>(records);
                return true;
            }
            break;
        case token_key_hash("ANTISTEALTHEFFECTIVENESS"):
            if (k == "ANTISTEALTHEFFECTIVENESS") {
                const auto& sp = sim.rules().special.types;
                const auto value = [&](uint32_t t) -> double {
                    if (t >= sp.size() || sp[t].detection_chance < 0.0f || !(sp[t].detect_interval > 0.0f)) return 0.0;
                    return static_cast<double>(sp[t].detection_chance / sp[t].detect_interval);
                };
                double v = 0.0, keep = 1.0;
                const auto add = [&](uint32_t t) {
                    const double pv = value(t);
                    v += pv * keep;
                    keep *= 1.0 - pv;
                };
                const gal::PlanetState& ps = planets[p];
                for (const uint32_t f : ps.orbit)
                    if (f < sim.fleets().size() && sim.fleets()[f].alive && side(enemy, sim.fleets()[f].owner))
                        for (const ObjectHandle u : sim.fleets()[f].contents)
                            if (st.alive(u)) add(static_cast<uint32_t>(st.type(u)));
                for (const ObjectHandle u : ps.surface) {
                    if (!st.alive(u)) continue;
                    const std::vector<uint32_t> members = sim.company_members(u);
                    if (members.empty()) add(static_cast<uint32_t>(st.type(u)));
                    for (const uint32_t t : members) add(t);
                }
                out = v;
                return true;
            }
            break;
        default: break;
    }
    return no_path();  // bare EnemyForce / FriendlyForce and unknown leaves are not registered
}

}  // namespace alamo::ai
