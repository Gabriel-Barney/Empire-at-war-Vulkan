// #2430: directed galactic production and AI perception probes.
#if defined(ALAMO_HEADLESS_HAVE_SIM) && defined(ALAMO_SIM_HAVE_BATTLES)
#include "sweep_detail.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "alamo/ai/ai_definitions.hpp"
#include "alamo/ai/galactic_ai_tokens.hpp"
#include "alamo/ai/tactical/tactical_perception.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/run_coverage.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_object_bridge.hpp"
#include "alamo/sim/battle_recipe.hpp"

namespace alamo_headless::sweep {

// Each probe gets a fresh galaxy. Use the real build gates, queue, clock and sell offer.
struct SweepGalaxy {
    objects::IdCounter ids;
    objects::ObjectStore store;
    SimRng rng;
    galactic::GalacticSim galaxy;

    SweepGalaxy(const Data& d, uint32_t seed)
        : store(objects::ModeKind::Galactic, objects::StoreKind::Primary, d.types, &ids), rng(seed), galaxy(d.rules, store, rng) {}

    // Destroyed objects can leave the store while the queue advances. Identify new objects by id.
    objects::ObjectHandle built_unit(uint32_t type, objects::ObjectId first) const {
        for (auto unit : store.owned_by(0))
            if (store.alive(unit) && store.id(unit) >= first && store.type(unit) == type) return unit;
        return {};
    }
};

std::string production_probe(const Data& d, const Args& a, uint32_t type) {
    using namespace galactic;
    const auto& t = d.rules.types[type];
    GalacticSetup setup = d.setup;
    auto& player = setup.players.front();
    player.faction = t.affiliation.front();
    player.tech_level = std::max(0, t.tech_level);
    player.max_tech_level = std::max({player.max_tech_level, player.tech_level, t.advances_tech});
    player.home = 0;
    player.credits = static_cast<float>(t.build_cost) * 4.0f;
    setup.leaning = {0, 0, 1};
    uint32_t home = kNoIndex, restricted = kNoIndex;
    int32_t best_slots = -1;
    for (uint32_t i = 0; i < d.rules.types.size(); ++i) {
        const auto& planet = d.rules.types[i];
        if (planet.kind != UnitKind::Planet) continue;
        if ((planet.restricted_categories & t.categories) != 0) restricted = i;
        if (d.rules.planet_restricts(i, type)) continue;
        if (!t.required_planets.empty() && std::find(t.required_planets.begin(), t.required_planets.end(), i) == t.required_planets.end()) continue;
        if (planet.max_space_base < std::max(t.required_star_base, t.base_level)) continue;
        const int32_t slots = is_orbital_structure_type(t) ? planet.orbital_structure_slots : planet.ground_structure_slots;
        if (home == kNoIndex || (best_slots >= 0 && (slots > best_slots || slots < 0))) {
            home = i;
            best_slots = slots;
        }
    }
    const auto entry = "{\"type\": " + json_string(t.name);
    if (home == kNoIndex) return entry + ", \"failed\": [\"no_eligible_planet\"]}";
    setup.planet_type[0] = home;
    if (restricted != kNoIndex) setup.planet_type[1] = restricted;
    setup.special_case_production.emplace_back(home, type);
    for (const auto& group : t.required_special_groups)
        if (!group.empty() && group.front() != kNoIndex) setup.forces.push_back({0, 0, group.front()});
    for (auto unit : t.required_orbiting_units) setup.forces.push_back({0, 0, unit});
    const auto find_base = [&](int32_t level) {
        uint32_t fallback = kNoIndex;
        for (uint32_t i = 0; i < d.rules.types.size(); ++i) {
            const auto& base = d.rules.types[i];
            if (i == type) continue;
            if (level ? !is_star_base_type(base) || base.base_level != level : !is_ground_structure_type(base)) continue;
            if (std::find(base.affiliation.begin(), base.affiliation.end(), player.faction) != base.affiliation.end()) return i;
            fallback = i;  // A starting force may include a captured base.
        }
        return fallback;
    };
    const int32_t level = std::max(t.required_star_base, is_star_base_type(t) ? t.base_level - 1 : is_orbital_structure_type(t) ? 1 : 0);
    if (level > 0) {
        const auto base = find_base(level);
        if (base != kNoIndex) setup.forces.push_back({0, 0, base});
    }
    SweepGalaxy probe(d, a.seed);
    auto& sim = probe.galaxy;
    if (!sim.start(setup)) return entry + ", \"failed\": [\"start\"]}";
    sim.unlock_tech(0, type);
    if (t.required_ground_base > 0) {
        const auto base = find_base(0);
        for (int32_t i = 0; i < t.required_ground_base && base != kNoIndex && sim.ground_base_level(0) < t.required_ground_base; ++i) {
            const int32_t before = sim.ground_base_level(0);
            sim.spawn_unit(0, 0, base);
            if (sim.ground_base_level(0) <= before) break;
        }
    }
    std::vector<std::string> failed, limits;
    if (restricted != kNoIndex) {
        const auto restriction = sim.build_check(0, 1, type);
        if (sim.enqueue(0, 1, type) == commands::RejectReason::None || restriction.step != 12)
            failed.emplace_back("planet_restriction");
    }
    const auto gate = sim.build_check(0, 0, type, true);
    const int32_t cost = sim.build_cost_for(0, 0, type);
    const float seconds = sim.build_time_for(0, 0, type);
    const int32_t population = sim.population_used(0);
    const float credits = sim.credits(0);
    const bool accepted = sim.enqueue(0, 0, type) == commands::RejectReason::None;
    const bool prohibited = t.limit_lifetime == 0 || t.limit_current == 0 ||
                            (t.max_instances_per_planet == 0 && (is_ground_structure_type(t) || is_orbital_structure_type(t)));
    if (prohibited == accepted) failed.emplace_back("build_gate:" + std::to_string(gate.step));
    bool completed = false, sold = false, moved = false, jump_capable = false;
    bool current_checked = gate.step == 23, lifetime_checked = gate.step == 22;
    int32_t frames = 0;
    const int32_t expected = econ::timer_frames(seconds);
    float queued_cost = 0;
    if (accepted) {
        const auto& q = sim.planets()[0].queue[static_cast<size_t>(sim.queue_kind(type))];
        if (q.empty()) return entry + ", \"failed\": [\"missing_queue\"]}";
        const bool misread = d.synthetic && t.name == "SWP_Misread_Factory";
        queued_cost = q.front().cost;
        if (queued_cost != static_cast<float>(misread ? cost / 2 : cost) ||
            (!sim.pays_as_you_go(0) && sim.credits(0) != credits - queued_cost)) failed.emplace_back("build_cost");
        if (sim.population_used(0) - population != t.population) failed.emplace_back("population_queued");
        // Extra starting units on the other planet reach the current cap without using queue slots.
        constexpr int32_t max_copies = 128;  // limit: guard repeated builds on effectively unlimited types
        if (t.limit_current > max_copies) limits.emplace_back("current_copies");
        else if (t.limit_current > 0) {
            std::vector<objects::ObjectHandle> extras;
            for (int32_t i = sim.live_count(0, type) + 1; i < t.limit_current; ++i) {
                const auto unit = sim.spawn_unit(0, 1, type);
                if (!unit) break;
                extras.push_back(unit);
            }
            current_checked = sim.live_count(0, type) + 1 >= t.limit_current;
            if (current_checked && (sim.type_globally_buildable(0, type) || sim.can_enqueue(0, 0, type) == commands::RejectReason::None))
                failed.emplace_back("limit_current");
            for (auto unit : extras) sim.destroy_object(unit);
        }
        constexpr int32_t max_frames = 108000;  // limit: guard an hour of galactic production per type
        const auto first = probe.ids.next();
        while (!q.empty() && frames < max_frames && frames <= static_cast<int64_t>(expected) + 2) {
            sim.update();
            ++frames;
        }
        completed = q.empty() && sim.built_count(0, type) > 0;
        if (!q.empty() && frames == max_frames && frames <= static_cast<int64_t>(expected) + 2) {
            limits.emplace_back("frames");
        } else {
            if (!completed) failed.emplace_back("completion");
            if (frames < expected || frames > static_cast<int64_t>(expected) + 2) failed.emplace_back("build_time");
        }
        if (completed && !t.advances_tech) {
            if (d.synthetic && t.name == "SWP_Lost_Ship") sim.destroy_object(probe.built_unit(type, first));
            const auto unit = probe.built_unit(type, first);
            if (!probe.store.alive(unit)) {
                // Retail 0x400b40 creates nothing without a galactic dummy. An allocated product that
                // disappeared still needs investigation, regardless of the declared behaviours.
                const bool no_dummy = t.dummy == 0 && probe.ids.next() == first;
                failed.emplace_back(no_dummy ? "no_galactic_dummy" : "spawn");
            } else {
                // Starbases reserve population in the queue and leave the live count unchanged.
                if (sim.population_used(0, false) - population != (is_star_base_type(t) ? 0 : t.population))
                    failed.emplace_back("population");
                const bool offer = sim.sell_offer(0, unit, 0).has_value();
                using Sellable = TypeSpecial::Sellable;
                const auto sellable = d.rules.special.type(type).sellable;
                if ((offer && sellable == Sellable::Never) || (!offer && sellable == Sellable::Always)) failed.emplace_back("sellable");
                auto fleet = sim.fleet_containing(unit);
                if (fleet == kNoFleet && t.kind == UnitKind::GroundUnit) fleet = sim.lift_into_new_fleet(0, 0, {&unit, 1});
                if (fleet != kNoFleet) {
                    jump_capable = sim.can_jump(sim.fleets()[fleet].contents);
                    moved = sim.move_fleet(0, fleet, 1) == commands::RejectReason::None;
                    if (moved != jump_capable) failed.emplace_back("move");
                }
                if (offer) {
                    sold = sim.sell(0, unit) == commands::RejectReason::None && !probe.store.alive(unit);
                    if (!sold) failed.emplace_back("sell");
                }
            }
        }
        // A sale or removal frees the current cap but must not reset the lifetime count.
        if (t.limit_lifetime > max_copies) limits.emplace_back("lifetime_copies");
        else if (completed && t.limit_lifetime > 0) {
            if (!sold && t.limit_lifetime > 1)
                if (const auto unit = probe.built_unit(type, first)) sim.destroy_object(unit);
            int32_t elapsed = frames;
            for (int32_t n = 1; n < t.limit_lifetime && elapsed < max_frames; ++n) {
                sim.add_credits(0, static_cast<float>(cost));
                const auto before = probe.ids.next();
                if (sim.enqueue(0, 0, type) != commands::RejectReason::None) break;
                while (!q.empty() && elapsed < max_frames) {
                    sim.update();
                    ++elapsed;
                }
                if (const auto unit = probe.built_unit(type, before)) sim.destroy_object(unit);
            }
            lifetime_checked = sim.built_count(0, type) >= t.limit_lifetime;
            if (!lifetime_checked && elapsed == max_frames) limits.emplace_back("frames");
            if (lifetime_checked && (sim.type_globally_buildable(0, type) || sim.can_enqueue(0, 0, type) == commands::RejectReason::None))
                failed.emplace_back("limit_lifetime");
        }
    }
    return entry + ", \"planet\": " + json_string(d.rules.types[home].name) + ", \"cost\": " + std::to_string(cost) +
           ", \"queued_cost\": " + (accepted ? json_number(queued_cost) : "null") +
           ", \"timer_frames\": " + std::to_string(expected) +
           ", \"limit_hit\": " + json_strings(limits) +
           ", \"current_limit_checked\": " + (current_checked ? "true" : "false") +
           ", \"lifetime_limit_checked\": " + (lifetime_checked ? "true" : "false") +
           ", \"frames\": " + std::to_string(frames) + ", \"completed\": " + (completed ? "true" : "false") +
           ", \"jump_capable\": " + (jump_capable ? "true" : "false") +
           ", \"restricted_planet_checked\": " + (restricted != kNoIndex ? "true" : "false") +
           ", \"sold\": " + (sold ? "true" : "false") + ", \"moved\": " + (moved ? "true" : "false") +
           ", \"failed\": " + json_strings(failed) + "}";
}

// Some leaves compare names and return a valid zero even for a misspelled reference.
std::string unresolved_parameter(const Data& d, const ai::Expression& expr) {
    for (const auto& param : expr.params) {
        if (param.value.kind != ai::ParamValue::Kind::String) continue;
        const auto& name = param.value.text;
        const bool planet = ascii_iequals(param.name, "Parameter_Planet");
        if (planet || ascii_iequals(param.name, "Parameter_Type")) {
            const auto type = d.rules.find_type(name);
            if (type == galactic::kNoIndex || (planet && d.rules.types[type].kind != galactic::UnitKind::Planet))
                return "unresolved " + param.name + " " + name;
        } else if (ascii_iequals(param.name, "Parameter_Category") &&
                   !d.types.enums().get(objects::EnumId::GameObjectCategory).convert(name))
            return "unresolved category " + name;
    }
    return {};
}

bool perception_probes(Data& d, const Args& a, std::vector<std::string>& entries, std::string& err) {
    ai::EquationSet equations;
    const auto paths = d.vfs ? d.vfs->list(ai::kPerceptionEquationGlob)
                             : std::vector<std::string>{"Data\\XML\\AI\\PerceptualEquations\\Sweep.xml"};
    const auto loaded = ai::load_equation_files(*d.files, paths, equations);
    if (loaded.files_failed) {
        err = std::to_string(loaded.files_failed) + " perception file(s) failed to load";
        if (!loaded.messages.empty()) err += ": " + loaded.messages.front();
        return false;
    }
    ai::EvalContext context;
    context.self = 0;
    context.enemy = 1;
    context.human = 0;
    context.target = context.location = 0;
    context.game_seed = a.seed;
    const auto evaluate = [&](const char* mode, const ai::TokenResolver& resolver) {
        for (uint32_t i = 0; i < equations.size() && (!a.limit || i < a.limit); ++i) {
            const auto& eq = equations.equation(i);
            ai::EvalResult result;
            std::string error;
            if (!eq.parsed) error = eq.error.message;
            else {
                result = ai::evaluate(equations, i, context, resolver);
                if (!result.ok) {
                    error = ai::eval_error_name(result.error);
                    const auto site = ai::eval_failure_site(equations, result);
                    if (!site.empty() && site != error) error += " " + site;
                } else if (!std::isfinite(result.value)) error = "non-finite";
                else error = unresolved_parameter(d, eq.expr);
            }
            if (auto* rec = coverage::recorder(); rec && !error.empty())
                rec->count(coverage::Table::PerceptionFailures, eq.name, error);
            char value[48];
            std::snprintf(value, sizeof value, "%.17g", result.value);
            entries.push_back("{\"type\": " + json_string(eq.name) + ", \"context\": " + json_string(mode) +
                              ", \"file\": " + json_string(eq.file) + ", \"line\": " + std::to_string(eq.line) +
                              ", \"error\": " + json_string(error) + ", \"value\": " + (error.empty() ? value : "null") +
                              ", \"failed\": " + (error.empty() ? "[]" : "[\"perception\"]") + "}");
        }
    };
    {
        auto probe = std::make_unique<SweepGalaxy>(d, a.seed);
        d.setup.leaning = {0, 0, 1};
        if (!probe->galaxy.start(d.setup)) {
            err = "galaxy failed to start";
            return false;
        }
        const auto types = ai::make_galactic_ai_type_info(d.types);
        auto resolver = std::make_unique<ai::GalacticSimTokenResolver>(probe->galaxy, types, ai::GalacticSimTokenResolver::Hooks{});
        resolver->set_category_enum(&d.types.enums().get(objects::EnumId::GameObjectCategory));
        resolver->refresh(probe->galaxy.frame());
        evaluate("galactic", *resolver);
    }
    ai::AiDefinitions defs;
    sim::TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &equations;
    setup.files = d.files.get();
    if (d.vfs) {
        const auto list = [&](std::string_view glob) { return d.vfs->list(glob); };
        ai::load_ai_definitions(*d.files, ai::list_ai_data(list), defs);
        sim::load_tactical_ai_data(setup, *d.files, &d.db.constants(), list);
    }
    jobs::JobSystem js(jobs::JobSystemConfig{a.workers});
    for (bool land : {false, true}) {
        d.land = land;
        d.map_name = land ? "SWP_Land" : "SWP_Space";
        d.map.space.present = !land;
        d.map.terrain.present = land;
        Session session;
        if (!session.start(d, js, a, err)) return false;
        auto& battle = *session.battles->battle();
        auto& mode = *session.host->tactical();
        lua::ObjectBridge spawner;
        sim::make_object_bridge(battle, [&] { return &mode; }, spawner);
        for (uint32_t type = 0; type < d.rules.types.size(); ++type) {
            if (!unit_fits(d, type) || d.types.get(type, land ? objects::tags::LandBehavior : objects::tags::SpaceBehavior).empty())
                continue;
            objects::SpawnParams target;
            target.type = type;
            target.owner = 1;
            if (spawner.spawn(target, lua::ScriptSpawn::PlacedUnit)) break;
        }
        auto bridge = std::make_unique<sim::BattleAi>(battle, mode, *session.host, setup);
        ai::tactical::PerceptionWorld world;
        std::vector<ai::tactical::TacticalAiObject> objects;
        bridge->fill(world, objects);
        ai::tactical::TacticalPerception perception;
        world.index();
        perception.init(world.mode, setup.constants, world.map, world.player_count(), {}, {ai::tactical::category_mask_from(d.types.enums())});
        for (const auto& obj : world.objects) perception.grid().register_object(world, obj.id, 1);
        context.target = world.objects.empty() ? -1 : perception.register_unit(world, world.objects.front().id);
        context.location = -1;
        evaluate(land ? "land" : "space", perception.resolver(world));
    }
    return true;
}

}  // namespace alamo_headless::sweep
#endif
