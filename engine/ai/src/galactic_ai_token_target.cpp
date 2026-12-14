#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

bool GalacticSimTokenResolver::Impl::resolve_target(size_t p, std::string_view k, std::span<const Param> params, double& out) const {
    const gal::PlanetState& ps = planets[p];
    const auto ip = static_cast<int32_t>(p);
    if (k.substr(0, 11) == "ENEMYFORCE.") return resolve_force(p, true, k.substr(11), params, out);
    if (k.substr(0, 14) == "FRIENDLYFORCE.") return resolve_force(p, false, k.substr(14), params, out);
    if (k == "TARGETPOLITICALCONTROL") {
        const double v = static_cast<double>(static_cast<int32_t>(std::fabs(ps.control))) / gc_int(rules.constants.max_political_control);
        out = political_player(p) != ctx.self ? -v : v;
        return true;
    }
    if (k == "TARGETPLAYERID") {
        out = political_player(p);
        return true;
    }
    // IsBuilding, PlanetPerceptualEvaluator 0x65d740 [H] (#692): 1 when the planet's owner is Self and either of its
    // two production queues (ground, space) holds an entry (0x401960: queue i's count > 0), else 0. Not cached.
    if (k == "ISBUILDING") {
        out = b2d(ps.owner == ctx.self && valid_player(ctx.self) && (!ps.queue[0].empty() || !ps.queue[1].empty()));
        return true;
    }
    if (k == "ISHUMANCONTROLLED") {
        out = b2d(valid_player(ps.owner) && players[static_cast<size_t>(ps.owner)].human);
        return true;
    }
    const gal::EconomyConstants& gc = rules.constants;
    if (k == "STARBASELEVEL") return out = ps.starbase_level / gc_int(gc.max_starbase_level), true;
    if (k == "STARBASELEVELUNNORMALIZED") return out = ps.starbase_level, true;
    if (k == "GROUNDBASELEVEL") return out = sim.ground_base_level(static_cast<PlanetIndex>(p)) / gc_int(gc.max_groundbase_level), true;
    if (k == "GROUNDBASELEVELUNNORMALIZED") return out = sim.ground_base_level(static_cast<PlanetIndex>(p)), true;
    if (k == "MAXSTARBASELEVEL") return out = max_space_base(p) / gc_int(gc.max_starbase_level), true;
    if (k == "MAXSTARBASELEVELUNNORMALIZED") return out = max_space_base(p), true;
    // min(5, ...): a literal in retail too (0x372400 / 0x4b7eb0, MCX5_RE_ANSWERS Q1.2 [H]); the divisor is GC+0xF8.
    if (k == "MAXGROUNDBASELEVEL") return out = std::min(5, max_ground_base(p)) / gc_int(gc.max_groundbase_level), true;
    if (k == "MAXGROUNDBASELEVELUNNORMALIZED") return out = std::min(5, max_ground_base(p)), true;
    // Structure slots: D+0x230 ground slots (Special_Structures_Land), used 0x3f8af0 (galactic_slots.hpp, A2 f t01)
    // [port: no orbital (D+0x234) slots].
    const int32_t used_ground = galactic_ai_ground_slots_used(sim, static_cast<PlanetIndex>(p));
    if (k == "MAXSTRUCTURESLOTS") {  // 0x65e540: fails when GC+0xFC is 0 (MCX4_RE_ANSWERS_GALACTIC Q2.1)
        if (gc.max_special_structures == 0) return false;
        return out = max_ground_base(p) / gc_int(gc.max_special_structures), true;
    }
    if (k == "MAXSTRUCTURESLOTSUNNORMALIZED") return out = max_ground_base(p), true;
    if (k == "OPENSTRUCTURESLOTS")
        return cached(token_spec(TokenScope::Target, "OPENSTRUCTURESLOTS"), true, ip, params, [&](double& v) {
            const int32_t total = max_ground_base(p);
            v = total <= 0 ? 0.0 : 1.0 - static_cast<double>(used_ground) / static_cast<double>(total);
            return true;
        }, out);
    if (k == "OPENSTRUCTURESLOTSUNNORMALIZED") return out = max_ground_base(p) - used_ground, true;
    if (k == "OPENGROUNDCOMPANYSLOTS")
        return cached(token_spec(TokenScope::Target, "OPENGROUNDCOMPANYSLOTS"), true, ip, params, [&](double& v) {
            v = static_cast<double>(rules.constants.max_ground_forces_on_planet) - static_cast<double>(ps.surface.size());
            return true;
        }, out);
    if (k == "BASEINCOME" || k == "BASEINCOMENBTP")
        return cached_path(TokenScope::Target, k, true, ip, params, [&](double& v) {
            const int32_t group = political_player(p);
            double mx = 0.0;
            for (size_t i = 0; i < planets.size(); ++i)
                if (planets[i].is_planet && (k == "BASEINCOME" || political_player(i) == group))
                    mx = std::max(mx, static_cast<double>(planets[i].base_value));
            v = mx <= 0.0 ? 0.0 : std::clamp(static_cast<double>(ps.base_value) / mx, 0.0, 1.0);
            return true;
        }, out);
    if (k == "INCOMEUNNORMALIZED")
        return cached(token_spec(TokenScope::Target, "INCOMEUNNORMALIZED"), true, ip, params, [&](double& v) {
            v = planet_income(p);
            return true;
        }, out);
    if (k == "TRADEROUTES")
        return cached(token_spec(TokenScope::Target, "TRADEROUTES"), true, ip, params, [&](double& v) {
            double mx = 0.0;
            for (const gal::PlanetState& q : planets)
                if (q.is_planet) mx = std::max(mx, static_cast<double>(q.links.size()));
            v = ps.links.empty() || mx <= 0.0 ? 0.0 : static_cast<double>(ps.links.size()) / mx;
            return true;
        }, out);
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
    if (k == "CONNECTSISOLATEDPLANETSBYFORCE" || k == "CONNECTSISOLATEDPLANETSBYLENGTH" || k == "CONNECTSLARGESTISLANDS") {
        const Islands is = islands(ctx.self);
        out = b2d(k == "CONNECTSLARGESTISLANDS" ? is.largest[p] != 0 : is.connects[p] != 0);
        return true;
    }
    // mcx4 t02 (MCX4_GAL2_RE_ANSWERS Q1 token table) [H]: leaves 0x65c160 / 0x65c120 (Self's value, 0 when none) and
    // 0x65c040 / 0x65bf70 (the largest value over every player not friendly to Self, neutrals too; players without a
    // value skipped; from 0). Cache life 15 s; no leaf fails. No shipped equation uses them (mods only).
    if (k == "FRIENDLYINTERNALCONNECTIVITY" || k == "FRIENDLYEXTERNALCONNECTIVITY" || k == "ENEMYINTERNALCONNECTIVITY" ||
        k == "ENEMYEXTERNALCONNECTIVITY")
        return cached_path(TokenScope::Target, k, true, ip, params, [&](double& v) {
            const bool internal = k.find("INTERNAL") != std::string_view::npos;
            v = 0.0;
            if (k[0] == 'F') {
                v = std::max(0.0, connectivity(ctx.self, internal)[p]);
                return true;
            }
            for (size_t q = 0; q < players.size(); ++q)
                if (!friendly_to(ctx.self, static_cast<int32_t>(q)))
                    v = std::max(v, connectivity(static_cast<int32_t>(q), internal)[p]);
            return true;
        }, out);
    if (k == "ISCONNECTEDTO")
        return cached(token_spec(TokenScope::Target, "ISCONNECTEDTO"), true, ip, params, [&](double& v) {
            const std::vector<std::string_view> types = param_texts(params, "Parameter_Type");
            const bool fac = has_param(params, "Parameter_Faction");
            if (types.empty() && !fac) {
                v = 0.0;
                return true;
            }
            double a = 0.0;
            param_number(params, "Parameter_Attenuator", a);
            double best = 0.0;
            for (const uint32_t n : r.neighbours_[p]) {
                bool match = planets[n].type < rules.types.size() && type_named(planets[n].type, types);
                if (!match && fac) {
                    double f = 0.0;
                    if (!is_faction(planets[n].owner, params, f)) return false;
                    match = f > 0.0;
                }
                if (!match) continue;
                if (a <= 0.0) {
                    v = 1.0;
                    return true;
                }
                // d = 0 only for a trade-route neighbour (0x3f7b30, docs/re/PLANET_TRADE_ROUTE_LIST.md) [H]: a
                // free-hop neighbour keeps its distance
                const double d = trade_linked(p, n) ? 0.0 : distance(p, n);
                best = std::max(best, 1.0 - d / fleet_distance(sim) * a);
            }
            v = best;
            return true;
        }, out);
    if (k == "ISFACTION" || k == "OWNER.ISFACTION") return is_faction(ps.owner, params, out);
    if (k == "HASSTARBASEOFLEVEL") return has_base_of_level(p, false, params, out);
    if (k == "HASGROUNDBASEOFLEVEL") return has_base_of_level(p, true, params, out);
    if (k == "HASSTRUCTURE") return has_structure(p, params, false, out);
    if (k == "STRUCTURECOUNT") return has_structure(p, params, true, out);
    if (k == "HASCREDITSIPHON") return out = b2d(ps.siphon_player >= 0), true;
    if (k == "ISSURFACEACCESSIBLE") return out = b2d(sim.surface_accessible(static_cast<PlanetIndex>(p))), true;  // 0x375220 (destroyed -> 0)
    if (k == "ISCORRUPTED")
        return cached(token_spec(TokenScope::Target, "ISCORRUPTED"), true, ip, params, [&](double& v) {
            v = b2d(ps.corruption != gal::kCorruptionNone);  // false leaves the output unwritten (0) [H]
            return true;
        }, out);
    if (k == "ISCONNECTEDTOCORRUPTION")
        return cached(token_spec(TokenScope::Target, "ISCONNECTEDTOCORRUPTION"), true, ip, params, [&](double& v) {
            bool any = false;
            for (const uint32_t n : r.neighbours_[p]) any = any || planets[n].corruption != gal::kCorruptionNone;
            v = b2d(any);
            return true;
        }, out);
    if (k == "ISCORRUPTIONTRANSITIONACTIVE")
        return cached(token_spec(TokenScope::Target, "ISCORRUPTIONTRANSITIONACTIVE"), true, ip, params, [&](double& v) {
            v = b2d(sim.corruption_transition_active(static_cast<PlanetIndex>(p)));  // D+0x2E2 gaining || +0x2E3 removing
            return true;
        }, out);
    if (k == "TIMESINCECORRUPTIONCHANGE")  // 0x65f110, a2m t09 (A2M_T08_T10_T14_RE t08.3) [H]
        return out = galactic_ai_time_since_corruption_change(r.frame_, r.stamp_corruption_[p]), true;
    // P4 ai: type byte +0xBA = Planet_Retains_Residual_Influence, a bool that defaults true (OBJECT_TYPES §4.6 [H]).
    if (k == "RETAINSRESIDUALINFLUENCE")
        return out = b2d(ps.type >= r.types_.size() || r.types_[ps.type].retains_residual_influence), true;
    if (k == "TIMESINCESPACECONFLICT" || k == "TIMESINCEGROUNDCONFLICT" || k == "TIMESINCECONVERSION") {
        const int32_t s = k == "TIMESINCESPACECONFLICT" ? r.stamp_space_[p]
                          : k == "TIMESINCEGROUNDCONFLICT" ? r.stamp_ground_[p] : r.stamp_conversion_[p];
        out = galactic_ai_time_since_stamp(r.frame_, s);  // a2m t09 (t08.4) [H]: x spf, never = (double)1e18f
        return true;
    }
    if (k == "MARKUP") {
        out = r.hooks_.markup ? r.hooks_.markup(ctx.self, ip) : 0.0;
        return true;
    }
    // mcx8 t07 StoryTrigger on a planet (0x65eb10, lifetime 0; STORYB_T10_TRIGGER_AI §3.2) [H]: the player-root leaf with
    // the planet's game object as the flag's target, so only a TRIGGER_AI that named this planet (Param3) is seen.
    if (k == "STORYTRIGGER") {
        const std::vector<std::string_view> n = param_texts(params, "Parameter_Name");
        if (n.empty()) return false;
        const auto loc = static_cast<int32_t>(sim.store().id(ps.object));
        return out = b2d(r.hooks_.story_flag && r.hooks_.story_flag(ctx.self, n[0], loc)), true;
    }
    // mcx8 t07 HasIndigenousUnits (0x65c4e0, lifetime forever; AI_GALACTIC_TOKENS §1) [H]: over the planet type's
    // Potential_Indigenous_Power entries. No Parameter_Type: 1.0 if the type has any entry; else 1.0 if an entry's type
    // is one of the named types (an unknown name matches nothing). No owner, side or fog test; never fails on a planet.
    // [port] not cached: the value depends only on type data, so a cached and a fresh read agree.
    if (k == "HASINDIGENOUSUNITS") {
        const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
        const std::vector<SpawnMember>* list = ps.type < r.types_.size() ? &r.types_[ps.type].indigenous_power : nullptr;
        const bool hit = list != nullptr &&
                         (names.empty() ? !list->empty()
                                        : std::any_of(list->begin(), list->end(),
                                                      [&](const SpawnMember& m) { return type_named(m.type, names); }));
        return out = b2d(hit), true;
    }
    if (k.substr(0, 6) == "HINTS.") {
        for (const std::string_view h : kGalacticHints)
            if (k.substr(6) == h) {
                // #244 (0x6dee80): the AI player's campaign markup value for this planet, else the hint-set default;
                // a faction without a markup file has no Hints leaf (0x65f7b0) [M]
                out = 0.0;
                return !r.hooks_.hint || r.hooks_.hint(ctx.self, ip, h, out) ? true : no_path();
            }
        return no_path();
    }
    if (k == "TYPE.TOKEN") return out = static_cast<double>(ps.type), true;  // [L] the type evaluator's token
    // the planet's type evaluator is the global per-type evaluator the tactical side uses (A1_READINGS §23):
    // IsType = 1.0 when the planet's OWN type name is listed in Parameter_Type (case-insensitive), else 0.0; a planet
    // without a type fails. [M: the galactic wiring; the leaf is the shared one.] Stock galactic equations never use it;
    // Thrawn's Revenge picks planets by name with it (BasicGalacticEquations_Generated.xml, ...).
    if (k == "TYPE.ISTYPE") {
        if (ps.type >= rules.types.size()) return false;
        // param_texts' names without its vector (Thrawn's Revenge evaluates this leaf millions of times)
        const std::string_view own = rules.types[ps.type].name;
        bool named = false;
        for (const Param& q : params) {
            if (named || !ai_iequal(q.name, "Parameter_Type")) continue;
            if (q.value.kind == ParamValue::Kind::Enum) {
                for (const std::string& e : q.value.enum_values) named = named || ai_iequal(own, e);
            } else if (q.value.kind != ParamValue::Kind::Number) {
                named = ai_iequal(own, q.value.text);
            }
        }
        return out = b2d(named), true;
    }
    if (k == "BLACKMARKETABILITIESAVAILABLE" || k == "BLACKMARKETMINIMUMABILITYPRICE") {
        const bool avail = k == "BLACKMARKETABILITIESAVAILABLE";
        return cached_path(TokenScope::Target, k, true, ip, params,
                    [&](double& v) { return black_market(p, params, avail, v); }, out);
    }
    if (k == "BLACKMARKETPRICEMODIFIER")  // type float +0x800 (Planet_Black_Market_Modifier) [H]
        return cached(token_spec(TokenScope::Target, "BLACKMARKETPRICEMODIFIER"), true, ip, params, [&](double& v) {
            v = static_cast<double>(rules.special.type(ps.type).black_market_modifier);
            return true;
        }, out);
    // Target.Owner = the owner's galactic player evaluator (§8.2 "Roots"), for the player tokens TR uses through
    // it [M: the Owner sub-evaluator; other Owner.* player tokens stay unregistered here]. An unowned planet fails.
    if (k.substr(0, 6) == "OWNER.") {
        const std::string_view sub = k.substr(6);
        if (sub == "TIMESINCESPACEDEFENDER" || sub == "TIMESINCESPACEATTACKER" || sub == "TIMESINCEGROUNDDEFENDER" ||
            sub == "TIMESINCEGROUNDATTACKER" || sub == "BUDGETALLOCATION")
            return resolve_player(ps.owner, sub, params, out);
    }
    return no_path();  // IsContestable, HasBuiltObject, Force, TimeLastSeen*, ... are not registered
}

}  // namespace alamo::ai
