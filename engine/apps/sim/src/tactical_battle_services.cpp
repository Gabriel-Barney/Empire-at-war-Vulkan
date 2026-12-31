// SP5 (docs/SIMULATION.md "Services chain"): TacticalBattle::tick as a services phase graph.
//
// Every step of the tick is one service, declared in tick order with the components it reads and writes
// (tactical::services::ServiceGraph). Services whose sets are disjoint share a phase and may run at the same time
// (RunMode::Parallel); conflicting ones keep the tick order, so the result is the serial tick's. A step whose sets are
// not narrowed yet declares everything (kAll) and acts as a barrier. The profile laps of the old tick (tac.setup ...
// tac.victory) are barriers at the same places, so the per-segment zones keep their meaning.
//
// Checks (rule 3): the debug write check (--svc-check, BattleSettings::check) digests every checkable component
// after each service and reports one changed outside the service's write set; RunMode::Reverse runs each phase in
// reverse order, so an undeclared read shows as a CRC difference against the Serial run (tests: test_battles_services).
#include "alamo/core/log.hpp"
#include <atomic>
#include <cassert>
#include <cinttypes>
#include <cstdio>

#include "alamo/core/bytes.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "battle_hooks.hpp"
#include "tactical_battle_internal.hpp"

namespace alamo::sim {

namespace {

namespace svc = tactical::services;

// Components of the battle (bits of svc::ComponentSet). Checkable ones have a digest (service_digest).
enum Comp : uint32_t {
    cRng,        // the synced SimRng of the tick
    cStore,      // the mode's ObjectStore (objects, positions, owners, behaviours)       [checked: hash_state]
    cState,      // host state: the State save part (units, containers, timed objects, landings, retreat, victory,
                 //   stats, queues, fog flags / pings, L1 caches, pads, BT records, hangar records)   [checked]
    cMovement,   // Movement part (MovementSystem, hyperspace, engine control)                 [checked]
    cCombat,     // Combat part (CombatSystem, weather)                                        [checked]
    cAbilities,  // Abilities part (AbilitySystem, special weapons, space fields)              [checked]
    cGarrison,   // Garrison part                                                              [checked]
    cHangar,     // Hangar part (hangars, contents, production, engine loops)                  [checked]
    cFog,        // Fog part (FogOfWar)                                                        [checked]
    cDamage,     // Damage part (DamageTrackingStore)                                          [checked]
    cTrees,      // the mode's spatial trees and model cache
    cSignals,    // per-tick outputs read in the same tick (story feeds, events, engine-loop requests; not saved)
    cHooks,      // animation / audio hooks and their requests
    cHost,       // callbacks into the host: credits, order listeners (the AI), Lua / story feeds
    cCount
};
constexpr svc::ComponentSet bit(Comp c) { return svc::component(c); }
constexpr svc::ComponentSet kAll = svc::kEverything;
// the per-unit movement feeds (speed factors, collision info, attack targets, pair gates): units / containers, the store,
// combat's targets / flags / modifiers, ability overrides and garrison holders in; movement setters out
constexpr svc::ComponentSet kFeedReads = bit(cStore) | bit(cState) | bit(cCombat) | bit(cAbilities) | bit(cGarrison);
constexpr svc::ComponentSet kCheckable = bit(cRng) | bit(cStore) | bit(cState) | bit(cMovement) | bit(cCombat) | bit(cAbilities) |
                                         bit(cGarrison) | bit(cHangar) | bit(cFog) | bit(cDamage);

std::vector<std::string> comp_names() {
    return {"rng", "store", "state", "movement", "combat", "abilities", "garrison", "hangar", "fog", "damage",
            "trees", "signals", "hooks", "host"};
}

std::atomic<uint64_t> g_violations_total{0};

}  // namespace

void TacticalBattle::set_service_check(uint32_t every) {
    services_.checker.reset();
    if (every == 0) return;
    services_.checker = std::make_unique<svc::Checker>();
    services_.checker->every = every;
    services_.checker->checkable = kCheckable;
    services_.checker->digest = [this](uint32_t c) { return service_digest(c); };
    services_.checker->on_violation = [this](const std::string& s, uint32_t c) {
        g_violations_total.fetch_add(1);
        log::errorf("svc-check", "frame %u service %s changed '%s' outside its declared writes", frame_, s.c_str(),
                     comp_names()[c].c_str());
        assert(false && "services graph: a service changed a component outside its declared writes");
    };
}

uint64_t TacticalBattle::service_violations_total() { return g_violations_total.load(); }

uint64_t TacticalBattle::service_digest(uint32_t c) const {
    StateHasher h;
    const auto part = [&](SavePart p) {
        ByteWriter w;
        write_part(p, w);
        h.bytes(w.bytes().data(), w.bytes().size());
    };
    switch (static_cast<Comp>(c)) {
        case cRng:
            if (services_.tick.rng) {
                h.u32(services_.tick.rng->state());
                h.u64(services_.tick.rng->draws());
            }
            break;
        case cStore:
            if (services_.tick.mode) services_.tick.mode->primary().hash_state(h);
            break;
        case cState: part(SavePart::State); break;
        case cMovement: part(SavePart::Movement); break;
        case cCombat: part(SavePart::Combat); break;
        case cAbilities: part(SavePart::Abilities); break;
        case cGarrison: part(SavePart::Garrison); break;
        case cHangar: part(SavePart::Hangar); break;
        case cFog: part(SavePart::Fog); break;
        case cDamage: part(SavePart::Damage); break;
        default: break;
    }
    return h.digest();
}

void TacticalBattle::build_service_graph() {
    services_.graph = std::make_unique<svc::ServiceGraph>();
    services_.owner = this;
    svc::ServiceGraph& g = *services_.graph;
    g.set_component_names(comp_names());
    // sp0's step zone names (tac.s.*, docs/SIMULATION.md "Services chain"): one zone per service, timed by the runner.
    g.set_zone_prefix("tac.s.");
    const auto lap = [&g](const char* zone) { g.barrier(std::string("lap.") + zone, [zone] { profile::lap(zone); }); };

    // ---- setup -----------------------------------------------------------------------------------------------------
    // s78n t12 review: kills raised between ticks by command-phase ability effects - the vehicle thief's eject (unit
    // ability 46 / 18 off: Take_Damage kind 13 kills the stolen vehicle), a STIM_PACK that kills its user - are still in
    // the combat system's lists, which the coming combat tick clears. #402: consume what no consumer has read yet -
    // hardpoints, deaths, survivors (Die steps 5 and 7), in consume_events' order (consume_kill_events) - like the combat
    // tick's own kills. [port] before this the host never saw such a death (the object stayed, dead in combat only).
    g.add("late_deaths", kAll, kAll, [this] {
        if (has_unconsumed_kill_events()) {
            // the hooks get this tick's context first, so what a late death starts (its death clip, a corpse
            // clone) is stamped with the current frame, not with the tick before
            if (hooks_) hooks_->set_tick(services_.tick.rng, services_.tick.global_frame);
            consume_kill_events(*services_.tick.mode, *services_.tick.rng);
        }
    });
    // the last tick's records go (BattleRecords::begin_tick: a list the commands add to between ticks keeps those)
    g.add("clear", 0, bit(cSignals), [this] { records_.begin_tick(); });
    // S8 t17 (FIGHTER_FLYING §4.10 B): squadron of the shared team target, before this tick's orders
    g.add("share_groups", kAll, kAll, [this] { refresh_unit_facts(FactMoment::TickStart); });
    g.add("weather", kAll, kAll, [this] { l1_weather_tick(*services_.tick.rng); });  // L1 systems: land weather service
    // land tick step 4, after the weather (HERO_CLASH §2.1)
    g.add("hero_clash", kAll, kAll, [this] { hero_clash_tick(*services_.tick.mode, *services_.tick.rng, services_.tick.global_frame); });
    // fog of war: common-tick step 4, before the object services (owner: fog agent). FogOfWar::decay_step only.
    g.add("fog_decay", 0, bit(cFog), [this] { fog_decay(); });
    // station contents / skirmish tactical production (before the object services)
    g.add("hg_production", kAll, kAll, [this] { hg_production(*services_.tick.mode, *services_.tick.rng); });
    lap("tac.setup");

    // ---- orders: 1. reinforcements, 2. stand-in orders, 3. retreat coordinator -------------------------------------
    g.add("reinforce", kAll, kAll, [this] { reinforce(*services_.tick.mode, *services_.tick.rng, true); });
    g.add("landing", kAll, kAll, [this] { landing_service(*services_.tick.mode, *services_.tick.rng); });  // landing objects
    g.add("issue_orders", kAll, kAll, [this] {
        if (cfg_.order_interval > 0 && (frame_ - 1) % cfg_.order_interval == 0) issue_orders(*services_.tick.mode, *services_.tick.rng);
    });
    g.add("retreat", kAll, kAll, [this] { retreat_policy(); });
    g.add("retreat_end", kAll, kAll, [this] { retreat_.advance(retreat_rules(), *this); });
    lap("tac.orders");

    // ---- pre-move: attack blocks, 4. speed factors, movement inputs --------------------------------------------------
    // s78n t20 stage A: serial, ascending mover, before the collision feed and the movement tick
    // land Auto_Engage (the auto attack blocks of the land formation records) and the land scan flags
    g.add("land_engage", kAll, kAll, [this] {
        land_engage_service(*services_.tick.mode, *services_.tick.rng);
        land_waypoint_service(*services_.tick.mode, *services_.tick.rng);  // #489: the land stacks' arrival pops
    });
    g.add("attack_block", kAll, kAll, [this] { attack_block_service(*services_.tick.mode, *services_.tick.rng); });
    // CombatSystem::modifier refreshes the serialized per-unit cache after invalidation.
    g.add("speed_factors", kFeedReads, bit(cMovement) | bit(cCombat), [this] { refresh_unit_facts(FactMoment::MovementSpeeds); });
    // [port] fleet groups: slowest-member cap and straggler wait (no-op while no group exists)
    g.add("fleet", kAll, kAll, [this] { fleet_tick(*services_.tick.mode); });
    // targets / ranges / hero clashes for the land collision decisions
    g.add("collision_feed", kFeedReads, bit(cMovement), [this] { refresh_unit_facts(FactMoment::MovementContacts); });
    // S7 fighters: new squadrons (map start, reinforcements, hangar launches, wingmen) and params
    g.add("fighter_sync", kAll, kAll, [this] { fighter_sync(); });
    g.add("attack_targets", kFeedReads, bit(cMovement), [this] { refresh_unit_facts(FactMoment::MovementTargets); });
    // SPACE_AVOIDANCE: committed member transforms for the fighter avoidance hook
    g.add("avoid_snapshot", bit(cStore), bit(cMovement), [this] {
        if (space_) avoid_snapshot(services_.tick.mode->primary());
    });
    lap("tac.pre_move");

    // ---- movement --------------------------------------------------------------------------------------------------
    g.add("motion_snap", kAll, kAll, [this] { snapshot_unit_motion(services_.tick.mode->primary()); });  // #357: the death clones' V
    g.add("move_tick", kAll, kAll, [this] { movement_->tick(frame_, *services_.tick.rng, *services_.tick.pf); });
    // #1205: the TURRET of the units without a movement unit (tick_turrets' step for structures and satellites)
    g.add("structure_turrets", kAll, kAll, [this] { structure_turret_service(services_.tick.mode->primary()); });
    g.add("move_commit", kAll, kAll, [this] { movement_->commit(services_.tick.mode->primary()); });
    g.add("pushed_clones", kAll, kAll, [this] { kill_pushed_clones(*services_.tick.mode, *services_.tick.rng); });  // s78n t20 batch 1
    // the arrival turn's clip plays (synced variant draws), ascending id
    g.add("turn_clips", kAll, kAll, [this] { play_turn_clip_events(*services_.tick.rng, services_.tick.global_frame); });
    g.add("s4_exit_arrivals", kAll, kAll, [this] { s4_exit_arrivals(); });  // garrison hosts' +0xf8 hook
    // deploy clip ends (Is_Active, deploy flags, signal 0x29) before the combat tick
    g.add("deploy_sync", kAll, kAll, [this] { oi_deploy_sync(*services_.tick.mode); });
    lap("tac.movement");

    // ---- motion post ------------------------------------------------------------------------------------------------
    // enter_idle drops the squadrons' team targets (§4.7 step 4, §4.10 D)
    g.add("fighter_idle", kAll, kAll, [this] { fighter_enter_idle(); });
    // S7 fighters: Provoke / Retarget -> combat attack orders (before the combat tick)
    g.add("fighter_events", kAll, kAll, [this] { forward_fighter_events(); });
    g.add("despawn_crush", kAll, kAll, [this] {
        for (const objects::ObjectId id : movement_->despawned())  // §4.6: land bombers at their path end, no death effects
            if (const Unit* u = unit_by_id(id)) bt_kill_silently(*services_.tick.mode, u->h);
        events_.oi_crush.assign(movement_->crush_events().begin(), movement_->crush_events().end());  // OI tactical
    });
    g.add("l1_motion", kAll, kAll, [this] { l1_motion(*services_.tick.mode, *services_.tick.rng); });  // L1: hyperspace jumps, engine re-enables
    // the start fleet's hyperspace arrivals (timer draws, finishes)
    g.add("arrivals", kAll, kAll, [this] { arrival_service(*services_.tick.mode, *services_.tick.rng); });
    // Disable_Force_Abilities_Range emitters (Force-disable stamps)
    g.add("force_disable", kAll, kAll, [this] { l1_force_disable(*services_.tick.mode); });
    // engine loops: SimpleSpace locomotor services (moving first, then idle)
    g.add("engine_loops", kAll, kAll, [this] { hg_engine_service(); });
    // battle host: space squadrons / non-steering land squads at their members' box centre
    g.add("team_positions", kAll, kAll, [this] { bt_team_positions(*services_.tick.mode); });
    lap("tac.motion_post");

    // ---- trees ------------------------------------------------------------------------------------------------------
    g.add("trees", kAll, kAll, [this] {
        TacticalMode& mode = *services_.tick.mode;
        objects::ObjectStore& store = mode.primary();
        mode.resolve_models();  // after a load, before the boxes and the parallel sweeps read the model cache
        // SP5 (read old, write new, commit in index order): the boxes are computed per unit in parallel (const reads; the
        // model-cache entries bounds_of fills lazily are filled first, serially: prepare_bounds), each tree updated in unit
        // order.
        const auto n = static_cast<uint32_t>(units_.size());
        const auto want = [&](const Unit& u) { return u.alive && !u.retreated && u.movable && store.alive(u.h); };
        for (const Unit& u : units_)
            if (want(u)) mode.prepare_bounds(u.h);
        std::vector<tactical::Aabb> box(n);
        std::vector<uint8_t> has(n, 0);
        const auto fill = [&](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i)
                if (want(units_[i])) {
                    box[i] = mode.bounds_of(units_[i].h);
                    has[i] = 1;
                }
        };
        if (n >= services_.parallel_min) (*services_.tick.pf)(n, kSvcParallelGrain, fill);
        else fill(0, n);
        // the boxes go to each tree in unit order, the trees side by side (TreeSet::update_batch)
        std::vector<tactical::TreeSet::BoxUpdate> ups;
        ups.reserve(n);
        for (uint32_t i = 0; i < n; ++i)
            if (has[i]) ups.push_back({static_cast<tactical::EntityHandle>(units_[i].id), box[i]});
        if (n >= services_.parallel_min) mode.trees().update_batch(ups, *services_.tick.pf);
        else mode.trees().update_batch(ups);
        mode.trees().maintain(services_.tick.sim_time, *services_.tick.pf);
    });
    lap("tac.trees");
    g.add("anim", kAll, kAll, [this] { drive_animation(services_.tick.mode->primary(), *services_.tick.rng, services_.tick.global_frame); });
    lap("tac.anim");

    // ---- 5. combat (abilities run inside its serial phases), events -------------------------------------------------
    g.add("combat_flags", kAll, kAll, [this] { refresh_unit_facts(FactMoment::CombatTick); });
    g.add("s4_positions", kAll, kAll, [this] { s4_positions(*services_.tick.mode); });  // S4: garrisoned units sit on their holders
    // the land teams' TeamTargeting P_U (cleared after the combat tick)
    g.add("combat_team_pos", bit(cStore) | bit(cState), bit(cCombat), [this] { combat_team_positions(services_.tick.mode->primary()); });
    lap("tac.combat_pre");
    g.add("abilities_combat", kAll, kAll, [this] {
        // #382 / #402: from the combat tick on (it clears the lists), they are consume_events' to read; a kill in between
        // (consume_kill_events) leaves them to it
        events_.consumed = {kUnread, kUnread, kUnread};
        hooks_->set_tick(services_.tick.rng, services_.tick.global_frame);
        abilities_->tick(frame_, services_.tick.mode->trees(), *services_.tick.rng, *services_.tick.pf);
        oi_ability_anims(services_.tick.global_frame);  // this tick's ability clips on the animation world
        bt_base_shield_anims(services_.tick.global_frame, *services_.tick.rng);  // SHIELD_ON / SHIELD_OFF
        combat_->clear_team_positions();  // readers between ticks use the head's own position (save / load equal)
    });
    lap("tac.combat");
    g.add("consume_events", kAll, kAll, [this] { consume_events(*services_.tick.mode, *services_.tick.rng); });
    g.add("respawn", kAll, kAll, [this] { oi_respawn_due(*services_.tick.mode); });  // OI abilities: Tactical_Respawn due
    lap("tac.events");

    // ---- services ---------------------------------------------------------------------------------------------------
    g.add("hangars", kAll, kAll, [this] { hg_tick(*services_.tick.mode, *services_.tick.rng); });  // hangars: SPAWN_SQUADRON services, launches
    g.add("spawners", kAll, kAll, [this] { sp_tick(*services_.tick.mode, *services_.tick.rng); });  // indigenous spawners, debris
    // Saber_Throw throws / SWORD_CONTROL / SWORD_CATCH (after the saber's step)
    g.add("saber_throw", kAll, kAll, [this] { saber_throw_service(*services_.tick.mode); });
    // HOLSTER_WEAPON (engine-loop suppression, draw / holster SFX requests)
    g.add("holster", kAll, kAll, [this] { hg_holster_service(); });
    g.add("l1_weapons", kAll, kAll, [this] { l1_weapons(*services_.tick.mode, *services_.tick.rng); });  // L1: special-weapon volleys, TSW
    lap("tac.services");

    // ---- cleanup ----------------------------------------------------------------------------------------------------
    g.add("expire", kAll, kAll, [this] { expire_objects(*services_.tick.mode, *services_.tick.rng); });
    g.add("garrisons", kAll, kAll, [this] { s4_tick(*services_.tick.mode, *services_.tick.rng); });  // S4: garrison enters / exits / ejects, capture
    g.add("pads", kAll, kAll, [this] { pads_tick(*services_.tick.mode); });  // Int-final: build pads
    // skai: skirmish map battles: the Income_Stream credit trickle (credits through the host's callback)
    g.add("income", bit(cStore) | bit(cState), bit(cHost), [this] { sk_income(*services_.tick.mode); });
    // skirmish start-force re-delivery (SKIRMISH_SETUP §2.4): the garrison timer, the land pool / space pending list
    g.add("skirmish_redelivery", kAll, kAll, [this] { sk_garrison_tick(); });
    // battle host: base-shield secondary occupants follow the live shields (land): the passability grid, bt_.shields
    g.add("shield_stamps", bit(cStore) | bit(cCombat), bit(cMovement) | bit(cState), [this] { bt_shield_stamps(*services_.tick.mode); });
    // DAMAGE_TRACKING service step: the store's decay and each unit's next service frame
    g.add("damage_tracking", bit(cState), bit(cDamage) | bit(cState), [this] { service_damage_tracking(); });
    lap("tac.cleanup");

    // ---- fog --------------------------------------------------------------------------------------------------------
    // fog of war: REVEAL sources, attacker flashes (owner: fog agent). Reads positions / owners / behaviours (store),
    // units, shots and reveal modifiers (combat), weather (state: L1 weather), garrison state; writes the fog and its
    // ping list / weather-dirty flag (state).
    g.add("fog", bit(cStore) | bit(cState) | bit(cCombat) | bit(cAbilities) | bit(cGarrison) | bit(cTrees),
          bit(cFog) | bit(cState), [this] { fog_service(*services_.tick.mode); });
    g.add("fog_setup", kAll, kAll, [this] { fog_setup_tick(); });  // setup phase end (all humans ready / countdown)
    lap("tac.fog");

    // ---- queues, victory --------------------------------------------------------------------------------------------
    // q6: attacks on TEAM containers (re-pick, end), before the queues read the orders
    g.add("team_attack", kAll, kAll, [this] { team_attack_service(*services_.tick.mode, *services_.tick.rng); });
    // [port: Gabriel] 5b. queueable unit actions: completed orders start the next entry
    g.add("queues", kAll, kAll, [this] { advance_queues(*services_.tick.mode, *services_.tick.rng); });
    g.add("swap_back", kAll, kAll, [this] { refresh_unit_facts(FactMoment::TickEndSwaps); });  // jetpack swap back, signal 0x29
    g.add("stats", bit(cCombat), bit(cState), [this] {
        stats_.shots = combat_->stats().shots;
        stats_.hits = combat_->stats().hits;
    });
    // cu8j t01 (MOVEMENT §4.6.2): the movement coordinator update (retail common tick step 10, after the object services):
    // this tick's new coordinators compose their formations (the FormationClass ctor draws, the land stagger draws).
    // Orders given after it (the AI and story services of the host) compose at the next tick's.
    g.add("space_attack", kAll, kAll, [this] { space_attack_service(*services_.tick.mode, *services_.tick.rng); });
    g.add("coordinators", kAll, kAll, [this] { movement_->coordinator_update(frame_, services_.tick.global_frame, *services_.tick.rng); });
    // 6. victory. The victory monitor (losses since the last tick, countdown, end)
    g.add("victory", kAll, kAll, [this] { check_victory(*services_.tick.mode); });
    g.add("end_clones", kAll, kAll, [this] {
        if (finished_ && !visuals_.death_clones.empty()) remove_death_clones(*services_.tick.mode, nullptr);  // the clones end with it
    });
    g.add("space_obstacles", kAll, kAll, [this] { space_obstacles_sync(*services_.tick.mode); });  // refixf t02
    g.add("land_obstacles", kAll, kAll, [this] { land_obstacles_sync(*services_.tick.mode, *services_.tick.pf); });  // S8 t02
    g.add("engine_requests", kAll, kAll, [this] { hg_publish_engine_requests(); });  // engine loops: requests for audio
    // s78n t18 review: the gates the command phase reads follow this tick's deaths / retreats
    g.add("pair_gates", kFeedReads, bit(cMovement), [this] { refresh_unit_facts(FactMoment::TickEnd); });
    lap("tac.victory");
    g.build();
}

// #128 (docs/SIMULATION.md "Counter-based random streams"): service `stream`'s draws for `entity` this tick.
SimRng& TacticalBattle::svc_rng(uint32_t stream, uint64_t entity, SimRng& rng, SimRng& own) const {
    if (!services_.uses_stream(stream)) return rng;
    own = tactical::services::stream_rng(cfg_.session_seed, frame_, static_cast<tactical::services::StreamId>(stream), entity);
    return own;
}

void TacticalBattle::tick(TacticalMode& mode, SimRng& rng, const ParallelFor& pf, double sim_time, uint64_t global_frame) {
    if (finished_) {  // finished outside a tick (auto-resolve stop): the clones go before the mode pops
        if (!visuals_.death_clones.empty()) remove_death_clones(mode, nullptr);
        return;
    }
    ++frame_;
    events_.oi_global_frame = global_frame;
    stats_.frames = frame_;
    services_.tick = TickContext{&mode, &rng, &pf, sim_time, global_frame};
    if (services_.needs_graph(this)) {
        build_service_graph();
        set_service_check(cfg_.settings.check);
    }
    svc::Checker* const checker = services_.checker.get();
    services_.graph->run(pf, services_.mode, checker && checker->due(frame_) ? checker : nullptr);
    services_.tick = TickContext{};
    records_.end_tick();  // the records so far are this tick's report
}

}  // namespace alamo::sim
