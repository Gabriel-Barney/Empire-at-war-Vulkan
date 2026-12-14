#include "galactic_ai_impl.hpp"

#include "alamo/core/profile.hpp"

namespace alamo::ai {

// ================================================================ free store

bool GalacticAiWorld::Impl::free_store_move(int32_t script, ObjectHandle unit, const lua::AiArg& destination) {
    // Move_Object 0x68f5b0 (FIXPASS_GALACTIC §1.2) [H]. Refusals: paused / battle pending, not a free-store object, an
    // invalid destination, a unit not at a planet, in transit, or a landed transport at a blockaded planet.
    const int32_t player = script_player(script);
    if (player < 0 || !store.alive(unit) || store.owner(unit) != player || tf_owns(unit)) return false;
    if (sim.paused()) return false;
    const PlanetIndex dest = planet_arg(destination);
    if (!valid_planet(dest)) return false;
    const PlanetIndex at = planet_of_unit(unit);
    if (at == kInvalidPlanet) return false;
    if (unit_in_transit(unit)) return false;
    if (at == dest) return true;  // already there (on the surface or in a fleet orbiting it): true, nothing happens
    if (on_surface(unit) && sim.ai_blockaded(at)) return false;  // 0x3fa370 (A2GAL_READINGS 4): landed units stay
    // Launches a landed unit, splits the unit into its own fleet, then moves hop by hop (step_free_store_move).
    // A2 galactic: FleetManagement launch + form / detach. A ground company jumps as its Company_Transport_Unit
    // (STRATEGIC_GAPS §1.7); a unit that cannot jump by itself stays in the orbit fleet, which then moves with it.
    const bool jumps = unit_jumps(unit);
    if (on_surface(unit)) {
        if (!launch_and_form(player, at, unit, jumps ? kAloneFleet : gal::kNoFleet)) return false;
    } else {
        const uint32_t f = fleet_of_unit(unit);
        if (f == gal::kNoFleet || sim.fleets()[f].moving) return false;
        if (jumps && sim.fleets()[f].contents.size() > 1 &&
            fleet_op(player, gal::kFleetDetach, static_cast<uint32_t>(store.id(sim.planets()[at].object)),
                     static_cast<uint32_t>(store.id(sim.fleets()[f].object)), static_cast<uint32_t>(store.id(unit)),
                     "detach " + std::to_string(store.id(unit)) + " at " + planet_name(at)) != cmd::RejectReason::None)
            return false;
    }
    const uint32_t f = fleet_of_unit(unit);
    if (f == gal::kNoFleet || sim.fleets()[f].moving) return false;
    // The FreeStoreMovementBlockStatus (mode 0) joins the move list; its first Get_Next_Hop runs at once.
    fs_moves.push_back({unit, player, dest});
    step_free_store_move(fs_moves.back());
    if (fs_moves.back().done) fs_moves.pop_back();
    return true;
}

// 0x3f9270 (FIXPASS_GALACTIC §1.3 step 6) [H]: the starbase planet's owner, else the first orbiting fleet's owner
// [port: fleet state < 3 = an alive fleet in orbit; the transient test 0x3a9760 [L] is false for every fleet].
int32_t GalacticAiWorld::Impl::planet_orbit_owner(PlanetIndex p) const {
    if (!valid_planet(p)) return -1;
    const gal::PlanetState& ps = sim.planets()[p];
    std::vector<OrbitFleet> orbit;
    for (const uint32_t o : ps.orbit)
        if (o < sim.fleets().size() && sim.fleets()[o].alive) orbit.push_back({sim.fleets()[o].owner, false});
    const bool starbase = ps.starbase && store.alive(ps.starbase);
    const int32_t owner = ps.owner >= 0 ? ps.owner : -1;
    return orbit_owner(starbase, owner, orbit);
}

// FreeStoreMovementBlockStatus::Get_Next_Hop (0x71f710, FIXPASS_GALACTIC §1.3) [H]: the AI execution path finder's
// matrix of the last 90-frame recompute (never A*), the Friendly_Only test (every planet after the start has node cost
// 0), no fallback on failure (the unit stays in its split fleet), the orbit-owner check on path[1], then the hop
// executed directly. Re-queried at every arrival. [port] The arrival / pause signals are the execution service's poll of
// a stationary fleet (step_free_store_moves, before that service's matrix recompute).
void GalacticAiWorld::Impl::step_free_store_move(FreeStoreMove& m) {
    if (!store.alive(m.unit) || store.owner(m.unit) != m.player || tf_owns(m.unit)) {
        m.done = true;
        return;
    }
    const uint32_t f = fleet_of_unit(m.unit);
    if (f == gal::kNoFleet) {
        m.done = true;
        return;
    }
    const gal::FleetState& fs = sim.fleets()[f];
    if (fs.moving) return;  // in hyperspace: no arrival signal yet
    PlayerAi* pa = player_ai(m.player);
    if (!pa) {
        m.done = true;
        return;
    }
    const PlanetIndex cur = valid_planet(fs.planet) ? fs.planet : kInvalidPlanet;
    const FreeStoreHopResult r = free_store_next_hop(pa->paths, m.player, cur, m.dest, sim.paused(),
                                                     [this](PlanetIndex p) { return planet_orbit_owner(p); });
    switch (r.kind) {
        case FreeStoreHop::Wait: return;
        case FreeStoreHop::Arrived: m.done = true; return;
        case FreeStoreHop::NotOnPlanet:
            m.done = true;
            decide(m.player, "free store: fleet " + std::to_string(store.id(fs.object)) + " doesn't appear to be on a planet");
            return;
        case FreeStoreHop::NoPath:
            m.done = true;
            decide(m.player, "free store: Unable to find a path from " + planet_name(cur) + " to " + planet_name(m.dest));
            return;
        case FreeStoreHop::OrbitBlocked: m.done = true; return;
        case FreeStoreHop::Issue: break;
    }
    if (!move_fleet(m.player, f, r.hop)) m.done = true;
}

// Arrival / pause signals of the pending moves (issue order; the list order matters only for save / load).
void GalacticAiWorld::Impl::step_free_store_moves(int32_t player) {
    for (FreeStoreMove& m : fs_moves)
        if (m.player == player && !m.done) step_free_store_move(m);
    fs_moves.erase(std::remove_if(fs_moves.begin(), fs_moves.end(), [](const FreeStoreMove& m) { return m.done; }), fs_moves.end());
}

// Free-store unit hook 0x68fde0 step 2 (AI_GALACTIC §2.8) [H; port: once per execution service]. cu8g t04
// (CU8F_T04_T06_RE §2.2 [H]): the gate in the original's order, for each free-store unit U:
//   1. the store's player is not human;
//   2. Is_Unit_Safe (unit_safe) and not Is_Unit_In_Transit (unit_in_transit: no planet = no parent or a moving fleet,
//      which also covers a hyperspace destination; or a pending free-store move);
//   3. U has TRANSPORT and sits in a fleet F. [port] The sim carries a ground company in the fleet itself where the
//      original carries its Company_Transport_Unit, so "U has TRANSPORT" = U is a ground unit whose travel type
//      (GalacticSim::travel_type: the company's transport, else its own type) has the TRANSPORT behaviour. A TRANSPORT
//      unit that is not a ground unit (a hero ship carrying its team) is not a candidate: the port's op 5 lands ground
//      units only and would refuse it;
//   4. Prefer_Ground_Over_Space (true by default and for a unit without UNIT_AI);
//   5. F orbits a planet P with fewer ground forces than Max_Ground_Forces_On_Planet (0x3f9530: surface_forces) and an
//      accessible surface (0x375220: a destroyed planet has none).
// Then two FleetManagement events for U's owner: op 2 (detach U from F at P: a fleet of its own; nothing when it is
// already alone), then op 5 (land U on P). The port's former extra conditions: "fleet not moving" is step 2's transit
// test; "planet not in battle" is gone (not in the spec; a hostile fleet in orbit makes a ground unit unsafe, unit_safe's
// [L] reading). [port] "P owned by the player" stays: the port's op 5 lands only on the issuer's own planet (no invasion
// through op 5), so the original's outcome at a foreign planet is not modelled and nothing is built there (no detach
// either). Nothing is built while the galaxy is paused: both ops are refused then (NotAllowed).
void GalacticAiWorld::Impl::auto_land_free_units(int32_t player) {
    if (player < 0 || static_cast<size_t>(player) >= sim.players().size() || sim.players()[static_cast<size_t>(player)].human) return;
    if (sim.paused()) return;
    const auto& rules = sim.rules();
    // fleet_of_unit from one pass over the fleets, taken again after a landing changed them
    std::unordered_map<uint64_t, uint32_t> memo;
    bool memo_ok = false;
    struct Reset {
        const std::unordered_map<uint64_t, uint32_t>*& m;
        ~Reset() { m = nullptr; }
    } reset{fleet_memo};
    for (const ObjectHandle u : free_units(player)) {
        if (!memo_ok) {
            memo.clear();
            const auto fleets = sim.fleets();
            for (uint32_t i = 0; i < fleets.size(); ++i)
                if (fleets[i].alive)
                    for (const ObjectHandle c : fleets[i].contents) memo.try_emplace(c.value, i);  // the first fleet holds it
            memo_ok = true;
        }
        fleet_memo = &memo;
        if (!store.alive(u) || !unit_safe(u) || unit_in_transit(u)) continue;  // 2
        const gal::TypeInfo* ti = type_info(store.type(u));
        const gal::TypeInfo* tt = type_info(sim.travel_type(u));
        if (!ti || !ground_kind(ti->kind) || !tt || !tt->transport_behavior) continue;  // 3: TRANSPORT
        const uint32_t f = fleet_of_unit(u);
        if (f == gal::kNoFleet) continue;  // 3: in a fleet
        if (!sim.prefer_ground_over_space(u)) continue;  // 4: stays in orbit
        const PlanetIndex p = sim.fleets()[f].planet;  // 5
        if (!valid_planet(p)) continue;
        if (sim.surface_forces(p) >= rules.constants.max_ground_forces_on_planet) continue;
        if (!sim.surface_accessible(p)) continue;
        if (sim.planets()[p].owner != player) continue;  // [port] the port's op 5 refuses a foreign planet
        const uint32_t pid = static_cast<uint32_t>(store.id(sim.planets()[p].object));
        const uint32_t uid = static_cast<uint32_t>(store.id(u));
        fleet_memo = nullptr;  // the fleets change from here
        memo_ok = false;
        fleet_op(player, gal::kFleetDetach, pid, static_cast<uint32_t>(store.id(sim.fleets()[f].object)), uid,
                 "auto-land detach " + std::to_string(uid) + " at " + planet_name(p));
        const uint32_t g = fleet_of_unit(u);  // op 2 made U a fleet of its own (or it already was alone)
        if (g == gal::kNoFleet) continue;
        fleet_op(player, gal::kFleetLand, pid, static_cast<uint32_t>(store.id(sim.fleets()[g].object)), uid,
                 "auto-land " + std::to_string(uid) + " at " + planet_name(p));
    }
}

int32_t GalacticAiWorld::Impl::find_target(int32_t script, const lua::AiFindTargetRequest& r) {
    int32_t player = r.source.player;
    if (player < 0 && r.source.task_force >= 0) {
        const auto it = tfs.find(r.source.task_force);
        if (it != tfs.end()) player = it->second.player;
    }
    if (player < 0 && r.source.object) player = store.owner(r.source.object);
    if (player < 0) player = script_player(script);
    PlayerAi* pa = player_ai(player);
    if (!pa) return -1;
    bool ok = true;
    const uint32_t flags = parse_application_flags(r.application, &ok);
    Reachability reach = Reachability::Any;
    if (!r.reachability.empty()) parse_reachability(r.reachability, reach);
    // Reachable_Target (0x698360, A2L_T03_RE_ANSWERS Q1.1) [H]: the reachability test runs only when argument 6 gives a
    // source; it is the candidate's slot 7 (0x663810, Q1.2) from the source's planet at the level of argument 4, and a
    // result of 1e18 skips the candidate. No argument 6: no reachability test (slot 5 / the player-level flood are not
    // read). A source that resolves to no planet (an object in transit) gives 1e18 for every candidate. Plain FindTarget
    // has neither.
    const bool reachable = !r.reachability.empty();
    const bool have_source = reachable && r.relative.present;
    const PlanetIndex source = have_source ? planet_arg(r.relative) : kInvalidPlanet;
    const AiPathFinder* finder = have_source && valid_planet(source) ? ensure_path_finder(player) : nullptr;
    std::vector<PlanetIndex> path;  // slot7's path and hop weights: one buffer pair for every planet
    std::vector<uint32_t> wts;
    auto slot7 = [&](PlanetIndex t) -> double {
        if (!valid_planet(source) || !finder || !finder->created()) return kReachNone;
        if (source == t) return 0.0;
        finder->get_path(source, t, path, &wts);
        return ai_reach_path_cost(wts, path.size(), static_cast<int>(reach), sim.rules().constants.threat_reachability_tolerance);
    };
    // Range test (argument 7, Q1.1 step 4): 3-D distance^2 from the candidate to the source position, after Evaluate.
    // [M] the source object's position is taken as its planet's.
    const double range = have_source && r.max_distance > 0.0 ? r.max_distance : 0.0;
    std::vector<int32_t> cand;
    std::vector<double> value;
    const uint32_t eq = equation(r.perception);  // sp4a (S7): once, not per planet
    // The perception target list order: planet rows in reverse (legacy docs/re/A2M_T08_T10_T14_RE.md t14.7: the retail Rebel slice pick
    // lists Tatooine, Shola, Nal Hutta, Kashyyyk, Kuat, Felucia, Corellia, then the best, The_Maw) [H]. The first
    // highest score is the best, so the order decides which planet gets probability p.
    // The application and reachability tests read only the sim and the path finder, never the leaf cache or the
    // evaluation counters, so they run first for every planet; the perception values follow in list order.
    std::vector<uint32_t> listed;
    for (size_t k = sim.planets().size(); k-- > 0;) {  // target_list_at order: planet rows in reverse
        if (!sim.planets()[k].is_planet) continue;
        const auto t = static_cast<uint32_t>(k);
        if (!applies(player, static_cast<int32_t>(t), flags)) continue;
        if (have_source && slot7(static_cast<PlanetIndex>(t)) >= kReachNone) continue;
        listed.push_back(t);
    }
    // A pure equation's values on the fan-out, then counted in list order (the goal system's batch, #635): Thrawn's
    // Revenge's free store asks this for every free unit with ~170-leaf equations, seconds of one galactic tick.
    std::vector<double> batch_value;
    std::vector<uint8_t> batch_ok;
    constexpr size_t kMinFanOut = 4;  // fewer run in place (GoalSystem's threshold)
    const bool batched = listed.size() >= kMinFanOut && concurrent_equation(eq);
    if (batched) {
        ALAMO_PROFILE_SCOPE("ai.find_target.batch");
        batch_value.assign(listed.size(), 0.0);
        batch_ok.assign(listed.size(), 0);
        memo_guard();
        const int32_t opponent = pa->ctx.opponent;
        std::vector<uint32_t> todo;  // the planets without a reusable value
        for (size_t j = 0; j < listed.size(); ++j) {
            const auto it = target_memo.find({eq, player, opponent, static_cast<int32_t>(listed[j])});
            if (it == target_memo.end()) {
                todo.push_back(static_cast<uint32_t>(j));
                continue;
            }
            batch_ok[j] = 1;
            batch_value[j] = it->second;
        }
        std::vector<uint8_t> reusable(listed.size(), 0);
        if (!todo.empty()) {
            res.function_memo_on(random_free());
            cfg.pf(static_cast<uint32_t>(todo.size()), 1, [&](uint32_t b, uint32_t e) {
                for (uint32_t i = b; i < e; ++i) {
                    const uint32_t j = todo[i];
                    bool keep = false;
                    batch_ok[j] = evaluate_concurrent(player, opponent, eq, static_cast<int32_t>(listed[j]), batch_value[j], keep) ? 1 : 0;
                    reusable[j] = keep ? 1 : 0;
                }
            });
        }
        res.function_memo_off();
        for (const uint32_t j : todo)
            if (reusable[j]) target_memo.emplace(std::tuple{eq, player, opponent, static_cast<int32_t>(listed[j])}, batch_value[j]);
    }
    for (size_t j = 0; j < listed.size(); ++j) {
        const uint32_t t = listed[j];
        double v = 0.0;
        if (batched) {
            evaluated_batched(player, pa->ctx.opponent, eq, r.perception, static_cast<int32_t>(t), batch_ok[j] != 0, batch_value[j]);
            if (!batch_ok[j]) continue;
            v = batch_value[j];
        } else if (!evaluate_id(player, pa->ctx.opponent, eq, r.perception, static_cast<int32_t>(t), v)) {
            continue;
        }
        if (range > 0.0 && valid_planet(source)) {
            const Vec3 a = sim.planets()[t].position, b = sim.planets()[source].position;
            const double dx = static_cast<double>(a.x) - b.x, dy = static_cast<double>(a.y) - b.y, dz = static_cast<double>(a.z) - b.z;
            if (dx * dx + dy * dy + dz * dz > range * range) continue;
        }
        cand.push_back(static_cast<int32_t>(t));
        value.push_back(v);
    }
    // Selection (AI_TACTICAL §6.1 steps 4-5, FIXPASS_GALACTIC §1.5): at most one synced draw, only with >= 2 positive
    // candidates and p < 1.
    const int32_t i = find_target_pick(value, r.probability, [this](float total) { return rng.synced().range_float(0.0f, total); });
    return i >= 0 ? cand[static_cast<size_t>(i)] : -1;
}

// --- L1 final (script_remaining.hpp) ---
// Add_Force(unit): a live unit of the task force's player held by no task force joins it [port].
bool GalacticAiWorld::Impl::tf_add_unit(int32_t tf, ObjectHandle unit) {
    const auto it = tfs.find(tf);
    if (it == tfs.end() || !it->second.alive || !store.alive(unit) || store.owner(unit) != it->second.player || tf_owns(unit))
        return false;
    off_free_store(unit);
    tf_join(it->second, unit);
    it->second.had_units = true;
    return true;
}
// Refit_To_Definition(planet, budget) (legacy docs/re/AI_GALACTIC.md 2.4 [H] fill loop, L1_S4_REMAINING Â§2.12 [M]): percentage
// task-force definitions only (-3 otherwise). budget = 0: a finished status, nothing changes. budget > 0: repeat
//   1. pick a percent team by synced float roulette over its weight: the deficit max(0, pct/100 x (units + 1) - count)
//      [port: N = W/Wb x Max_Ground_Forces_On_Planet is not specified; all deficits 0 -> the percentages];
//   2. pick a type of the team uniformly with the synced int, rejecting (and retrying without) types the player
//      cannot build or with cost <= 0 [H]; a team without a buildable type gets weight 0;
//   3. stop when the budget is below the unit cost [H]; else the type joins the TF's wanted list (Produce_Force
//      builds it) and the budget drops by its cost.
// budget < 0 releases surplus [port]: units from the back of the list while their cost fits in -budget.
// Returns a Done status [port: the original's status 0x6c6500 waits for the scheduled builds].
int32_t GalacticAiWorld::Impl::tf_refit(int32_t tf, ObjectHandle planet, double budget) {
    const auto it = tfs.find(tf);
    if (it == tfs.end() || !it->second.alive) return -1;
    TaskForceRec& t = it->second;
    const auto pit = plans.find(t.plan);
    if (pit == plans.end() || pit->second.plan >= library.plans.size()) return -1;
    const uint32_t lib = pit->second.plan;
    const TaskForceDef& d = library.plans[lib].task_forces[t.def];
    if (!d.percent_based()) return -3;
    (void)planet;  // [port] the planet only selects the original's force limit (not specified)
    if (budget < 0.0) {
        double free = -budget;
        prune_tf(t);
        for (size_t i = t.units.size(); i-- > 0;) {
            const double c = static_cast<double>(cost_none(store.type(t.units[i])));
            if (c > free) break;
            free -= c;
            tf_release_unit(tf, t.units[i]);
        }
        return new_status(t.plan, tf, StatusKind::Done);
    }
    std::vector<uint32_t> count(d.teams.size(), 0);
    prune_tf(t);
    for (const ObjectHandle u : t.units) {
        const uint32_t ty = store.type(u);
        for (uint32_t k = 0; k < d.teams.size(); ++k) {
            const std::vector<uint32_t>& l = team_type_list(lib, t.def, k);
            if (std::find(l.begin(), l.end(), ty) != l.end()) {
                ++count[k];
                break;
            }
        }
    }
    for (const uint32_t ty : t.wanted)
        for (uint32_t k = 0; k < d.teams.size(); ++k) {
            const std::vector<uint32_t>& l = team_type_list(lib, t.def, k);
            if (std::find(l.begin(), l.end(), ty) != l.end()) {
                ++count[k];
                break;
            }
        }
    std::vector<bool> usable(d.teams.size(), true);
    for (uint32_t k = 0; k < d.teams.size(); ++k) usable[k] = d.teams[k].percent;
    double left = budget;
    for (int guard = 0; left > 0.0 && guard < 256; ++guard) {
        double units = 0.0;
        for (const uint32_t c : count) units += static_cast<double>(c);
        std::vector<float> w(d.teams.size(), 0.0f);
        float total = 0.0f;
        for (uint32_t k = 0; k < d.teams.size(); ++k) {
            if (!usable[k]) continue;
            const double share = static_cast<double>(d.teams[k].percent_value) / 100.0;
            w[k] = static_cast<float>(std::max(0.0, share * (units + 1.0) - static_cast<double>(count[k])));
            total += w[k];
        }
        if (total <= 0.0f)
            for (uint32_t k = 0; k < d.teams.size(); ++k) {
                w[k] = usable[k] ? d.teams[k].percent_value : 0.0f;
                total += w[k];
            }
        if (total <= 0.0f) break;
        const uint32_t team = pick_cumulative(w, rng.synced());
        if (team >= d.teams.size()) break;
        std::vector<uint32_t> cand = team_type_list(lib, t.def, team);
        uint32_t pick = kAiNone;
        while (!cand.empty()) {
            const int32_t i = rng.synced().range_int(0, static_cast<int32_t>(cand.size()) - 1);
            const uint32_t ty = cand[static_cast<size_t>(i)];
            if (galactic_ai_player_can_build(sim, t.player, ty) && cost_none(ty) > 0.0f) {
                pick = ty;
                break;
            }
            cand.erase(cand.begin() + i);
        }
        if (pick == kAiNone) {
            usable[team] = false;
            continue;
        }
        const double c = static_cast<double>(cost_none(pick));
        if (left < c) break;
        left -= c;
        t.wanted.push_back(pick);
        t.wanted_source.push_back(kInvalidPlanet);
        ++count[team];
    }
    return new_status(t.plan, tf, StatusKind::Done);
}
// FindTarget.Best_Of(tf, targets, perception) (0x697450: Human bound as FindTarget, AI_GALACTIC_TOKENS 6a) [port]: the
// target (planet of each entry) with the highest perception value > 0 for the task force's player (L1_S4_REMAINING
// Â§2.12 [H]: strict, first wins ties; failing evaluations skipped); no random draw. -1 when none qualifies.
int32_t GalacticAiWorld::Impl::best_of(int32_t script, int32_t tf, const std::vector<lua::AiArg>& targets, std::string_view perception) {
    int32_t player = script_player(script);
    if (const auto it = tfs.find(tf); it != tfs.end()) player = it->second.player;
    PlayerAi* pa = player_ai(player);
    if (!pa) return -1;
    const std::string fn(perception);
    const uint32_t eq = equation(fn);  // sp4a (S7): once, not per target
    int32_t best = -1;
    double best_v = 0.0;
    for (size_t i = 0; i < targets.size(); ++i) {
        const PlanetIndex p = planet_arg(targets[i]);
        if (!valid_planet(p)) continue;
        double v = 0.0;
        if (!evaluate_id(player, pa->ctx.opponent, eq, fn, static_cast<int32_t>(p), v) || !(v > 0.0)) continue;  // Â§2.12: > 0
        if (best < 0 || v > best_v) {
            best = static_cast<int32_t>(i);
            best_v = v;
        }
    }
    return best;
}
// --- end L1 final ---

void GalacticAiWorld::Impl::service_free_store(int32_t player) {
    PlayerAi* pa = player_ai(player);
    if (!pa || !pa->fs_vm) return;
    lua::LuaVm& vm = *pa->fs_vm;
    const double t = now_seconds(sim);
    vm.set_time(t);
    vm.set_frame(static_cast<uint32_t>(sim.frame()));
    if (!lua::global_is_nil(vm, "ServiceRate")) {
        const double rate = lua::global_number(vm, "ServiceRate", 0.0);
        const double last = lua::global_number(vm, "LastService", 0.0);
        if (t - last > rate) {
            vm.service_threads();
            lua::set_number_global(vm, "LastService", t);
        }
    }
    // UnitServiceRate -> On_Unit_Service per free unit. The shipped GalacticFreeStore misspells it
    // (UnitServciceRate), so this never runs in vanilla galactic - preserved [H].
    if (!lua::global_is_nil(vm, "UnitServiceRate")) {
        const double rate = lua::global_number(vm, "UnitServiceRate", 0.0);
        const double last = lua::global_number(vm, "LastUnitService", 0.0);
        if (t - last > rate) {
            for (const ObjectHandle u : free_units(player)) {
                if (unit_reserved.count(store.id(u)) != 0) continue;  // entry +0x30 set (0x4d5a70, A1_READINGS §28.5)
                lua::AiEventArg a;
                a.kind = lua::AiEventArg::Object;
                a.object = u;
                std::string err;
                if (!lua::call_global_function(vm, "On_Unit_Service", {a}, &err) && !err.empty())
                    errors.push_back("free store On_Unit_Service: " + err);
            }
            lua::set_number_global(vm, "LastUnitService", t);
        }
    }
    drain_world_requests(world, player, -1);
    append_script_errors(vm, "free store " + std::to_string(player) + ": ", errors);  // with SCRIPT ERROR lines
    lua::clear_script_logs(vm);
}

}  // namespace alamo::ai
