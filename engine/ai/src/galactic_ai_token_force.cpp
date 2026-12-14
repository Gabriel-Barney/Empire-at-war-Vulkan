#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

bool GalacticSimTokenResolver::Impl::resolve_force(size_t p, bool enemy, std::string_view k, std::span<const Param> params, double& out) const {
    auto opposite_total = [&](bool space, double& v) {
        double a = 0.0, b = 0.0;
        if (!game_force(enemy, space, false, a) || !game_force(!enemy, space, false, b)) return false;
        v = a + b;
        return true;
    };
    for (const bool space : {true, false}) {
        const std::string_view base = space ? "SPACETOTAL" : "GROUNDTOTAL";
        // k == base + suffix, without building the string (TR evaluates these leaves hundreds of times a tick)
        const auto is = [&](std::string_view suffix) { return k.size() == base.size() + suffix.size() && k.starts_with(base) && k.ends_with(suffix); };
        if (is("UNNORMALIZED")) return force_unn(p, enemy, space, params, out);
        if (is(".TIMELASTSEEN") || is(".TIMELASTSEENUNNORMALIZED")) {
            out = 0.0;  // fog off: always visible [H]
            return true;
        }
        if (is("") || is("NBTD") || is("NBPTM") || is("NBTT")) {
            return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
                double num = 0.0, den = 0.0;
                if (!force_unn(p, enemy, space, params, num)) return false;
                if (is("")) {
                    if (!opposite_total(space, den)) return false;
                } else if (is("NBTD")) {
                    if (!game_force(enemy, space, false, den)) return false;
                } else if (is("NBPTM")) {
                    if (!game_force(enemy, space, true, den)) return false;
                } else if (!force_unn(p, enemy, space, {}, den)) {
                    return false;
                }
                v = normalise(num, den);
                return true;
            }, out);
        }
        if (k == (space ? std::string_view("NEARBYSPACETOTAL") : std::string_view("NEARBYGROUNDTOTAL"))) {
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
        }
        if (k == (space ? std::string_view("HASSPACEFORCE") : std::string_view("HASGROUNDFORCE"))) return has_force(p, enemy, space, params, out);
        if (k == (space ? std::string_view("HASNEARBYSPACEFORCE") : std::string_view("HASNEARBYGROUNDFORCE"))) {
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
        }
        if (k == (space ? std::string_view("HASSPACEUNITSBITFIELD") : std::string_view("HASGROUNDUNITSBITFIELD"))) {
            return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
                const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
                uint64_t bits = 0;
                auto mark = [&](uint32_t t) {
                    for (size_t i = 0; i < names.size() && i < 52; ++i)
                        if (t < rules.types.size() && ai_iequal(rules.types[t].name, names[i])) bits |= uint64_t{1} << i;
                };
                const gal::PlanetState& ps = planets[p];
                if (space) {
                    for (const uint32_t f : ps.orbit)
                        if (f < sim.fleets().size() && sim.fleets()[f].alive && side(enemy, sim.fleets()[f].owner))
                            for (const ObjectHandle u : sim.fleets()[f].contents)
                                if (st.alive(u)) mark(st.type(u));
                } else {
                    for (const ObjectHandle u : ps.surface)
                        if (st.alive(u) && side(enemy, st.owner(u))) mark(st.type(u));
                }
                v = static_cast<double>(bits);
                return true;
            }, out);
        }
    }
    if (k == "MAINTENANCEUNNORMALIZED") return force_maintenance_unn(p, enemy, params, out);
    if (k == "MAINTENANCE") return force_maintenance(p, enemy, params, out);
    if (k == "STARBASETOTALUNNORMALIZED") {
        const gal::PlanetState& ps = planets[p];
        out = side(enemy, ps.owner) && ps.starbase && st.alive(ps.starbase) ? power(st.type(ps.starbase)) : 0.0;
        return true;
    }
    if (k == "GROUNDBASETOTALUNNORMALIZED") {
        // 0x6d9470 (AI_GALACTIC_TOKENS §9.12 [H]), lifetime 0 (live, not cached). No planet fails (the caller's
        // valid_planet); the planet failing the side filter -> 0.0, a success; no D -> fail [port: every planet has it].
        // Then Σ (double)(float) power over every ground structure (D+0x158) with no mask, owner or alive test [port: the
        // list holds live objects], plus 0x4b8000(D, all bits): the float sum, in list order, of the power of every
        // persisted record whose type resolves and has a non-zero category mask, widened. No Parameter_* is read.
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
    if (k == "ANTISTEALTHEFFECTIVENESS") {
        // #245 (0x6d9180, docs/re/ANTI_STEALTH_EFFECTIVENESS.md): v += p k, k *= 1 - p in double over the side's orbit
        // fleet contents, then every surface entry's members with no side filter [H]; the [port] differences (cargo
        // counted once, a member-less surface entry adding its own value) are in the note.
        const auto& sp = sim.rules().special.types;
        const auto value = [&](uint32_t t) -> double {
            // [port] no value without a positive interval: the constructor default of a missing
            // Detect_Interval_In_Seconds was not read [M], and 0 would make the union NaN.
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
    return no_path();  // bare EnemyForce / FriendlyForce and unknown leaves are not registered
}

}  // namespace alamo::ai
