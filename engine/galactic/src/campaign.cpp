#include "alamo/galactic/campaign.hpp"

#include <algorithm>
#include <limits>
#include <utility>

#include "alamo/objects/behaviors.hpp"

namespace alamo::galactic {

using objects::SpawnParams;
namespace beh = objects::beh;

namespace {

void note(std::vector<std::string>* diag, std::string msg) {
    if (diag) diag->push_back(std::move(msg));
}

}  // namespace

GalacticSim::GalacticSim(const GalacticRules& rules, objects::ObjectStore& store, SimRng& rng)
    : rules_(&rules), store_(&store), rng_(&rng) {}

// ---- helpers -----------------------------------------------------------------------------------------------

const FactionRules& GalacticSim::faction_of(int32_t player) const {
    static const FactionRules kNone{};
    if (!valid_player(player)) return kNone;
    const uint32_t f = players_[static_cast<size_t>(player)].faction;
    return f < rules_->factions.size() ? rules_->factions[f] : kNone;
}

bool GalacticSim::benefits(int32_t player) const { return faction_of(player).benefits_from_corruption; }

// ---- setup ---------------------------------------------------------------------------------------------------

bool GalacticSim::start(const GalacticSetup& setup, std::vector<std::string>* diagnostics) {
    auto_spy_types_.assign(rules_->types.size(), 0);
    for (uint32_t t = 0; t < rules_->types.size(); ++t) auto_spy_types_[t] = special().type(t).auto_spy_mask != 0 ? 1 : 0;
    map_ = setup.map;
    const size_t n = map_.planets.size();
    players_.clear();
    relations_.clear();
    planets_.assign(n, PlanetState{});
    fleets_.clear();
    live_fleets_.clear();
    records_.company_survivors.clear();  // mcx4 t22
    records_.paid_costs.clear();         // #191
    records_.particles.clear();
    records_.pathfinders.clear();        // #515
    records_.unit_fleet_hint.clear();
    records_.unit_planet_hint.clear();
    fleet_by_slot_.clear();
    planet_by_slot_.clear();
    records_.stealthed.clear();  // OI galactic
    records_.ground_shy.clear();  // cu8f t04b
    slot_choices_ = false;
    victory_.claims.clear();
    victory_.hold = 0;  // story t11
    victory_.deferred.clear();  // q6 t21
    victory_.records.clear();   // built from setup.victory once the players exist (below)
    victory_.side.clear();
    frame_ = pause_ = last_cycle_frame_ = next_cycle_frame_ = cycle_counter_ = 0;
    linked_battle_pending_ = false;
    reveal_.local_player = kNoPlayer;  // GRC: pinned below
    reveal_.auto_reveal = setup.planet_auto_reveal;
    reveal_.sfx = false;
    story_.autoresolve_disabled = !setup.autoresolve_allowed;  // mcx4 t07 (Q7.6 / Q7.4, L14)
    story_.story_campaign = setup.story_campaign;
    story_.autoresolve_exclusions = setup.autoresolve_exclusions;

    for (const PlayerSetup& ps : setup.players) {
        PlayerState p;
        p.faction = ps.faction;
        p.human = ps.human;
        p.ai = ps.ai;
        p.difficulty = ps.difficulty;
        p.account.credits = ps.credits;
        p.tech_level = ps.tech_level;
        p.max_tech_level = ps.max_tech_level;
        p.home = ps.home;  // player +0x188 (0x4af240 at campaign setup)
        players_.push_back(p);
    }
    last_income_.assign(players_.size(), 0.0f);
    neutral_player_ = kNoPlayer;
    for (size_t i = 0; i < players_.size(); ++i)
        if (faction_of(static_cast<int32_t>(i)).is_neutral) {
            neutral_player_ = static_cast<int32_t>(i);
            break;
        }
    if (players_.empty()) {
        note(diagnostics, "galactic: setup has no players");
        return false;
    }
    // REMAINING_GAPS 1.4 campaign start (0x292590): Set_Tech_Level(start, sweep) per player, in player order.
    if (setup.tech_sweep_at_start)
        for (size_t i = 0; i < players_.size(); ++i) {
            PlayerState& p = players_[i];
            const int32_t start = p.tech_level;
            p.tech_level = 0;  // the start level is applied through the setter (clamp + sweep)
            set_tech_level(static_cast<int32_t>(i), start, true);
        }

    // Planet objects, row order.
    for (size_t i = 0; i < n; ++i) {
        const uint32_t t = i < setup.planet_type.size() ? setup.planet_type[i] : kNoIndex;
        if (t == kNoIndex || t >= rules_->types.size() || !(map_.planets.flags[i] & kPlanetHasPlanetBehavior)) continue;
        PlanetState& p = planets_[i];
        const TypeInfo& ti = rules_->types[t];
        p.is_planet = true;
        p.type = t;
        p.position = map_.planets.position[i];
        p.base_value = ti.credit_value;
        p.black_market_influences = ti.black_market_influences;
        SpawnParams sp;
        sp.type = t;
        sp.owner = kNoPlayer;  // planets report their owner from the data pack (legacy docs/re/OBJECT_RUNTIME.md)
        sp.position = p.position;
        p.object = store_->create(sp);
        store_->add_behavior(p.object, beh::Planet);
        // PRODUCTION attach (after SELECTABLE and PLANET; A2J_RE_BUILD_MARKET §4) [H]: the ProductionDataPack builds
        // AIPlanetBuildQueue 0 then 1, each drawing its last-run frame as synced Get_Int(1, (int)(FPS + 0.5)).
        constexpr int32_t kPhaseHi = static_cast<int32_t>(static_cast<float>(econ::kFramesPerSecond) + 0.5f);
        for (int32_t& phase : p.queue_phase) phase = rng_->range_int(1, kPhaseHi);
        // mcx4 t01 (Q1, 0x3fae10, L8 pass 2 before the starting forces): the campaign's Special_Case_Production entries for
        // this planet's type whose object type has Build_Requires_Initial_Placement, file order, no duplicates.
        for (const auto& [planet_type, type] : setup.special_case_production)
            if (planet_type == t && type < rules_->types.size() && rules_->types[type].requires_initial_placement &&
                std::find(p.initial_placement.begin(), p.initial_placement.end(), type) == p.initial_placement.end())
                p.initial_placement.push_back(type);
        if (planet_by_slot_.size() <= p.object.slot()) planet_by_slot_.resize(p.object.slot() + 1, kInvalidPlanet);
        planet_by_slot_[p.object.slot()] = static_cast<PlanetIndex>(i);
    }
    for (size_t r = 0; r < map_.routes.size(); ++r) {
        planets_[map_.routes.point_a[r]].links.push_back(static_cast<uint32_t>(r));
        planets_[map_.routes.point_b[r]].links.push_back(static_cast<uint32_t>(r));
    }
    graph_ = PlanetGraph::build(map_);
    derived_.assign(n, Derived{});

    // Leaning: explicit, else the first starting force's player, else neutral [L].
    for (size_t i = 0; i < n; ++i)
        planets_[i].leaning = i < setup.leaning.size() ? setup.leaning[i] : kNoPlayer;
    if (setup.leaning.empty())
        for (const StartingForce& f : setup.forces)
            if (f.planet < n && planets_[f.planet].leaning == kNoPlayer) planets_[f.planet].leaning = f.player;
    for (PlanetState& p : planets_)
        if (p.leaning == kNoPlayer) p.leaning = neutral_player_;

    starting_join_ = setup.starting_ships_join;  // #1022: only while the starting forces are created
    for (const StartingForce& f : setup.forces) {
        if (!valid_player(f.player) || !valid_planet(f.planet) || f.type >= rules_->types.size()) {
            note(diagnostics, "galactic: starting force skipped (bad player/planet/type)");
            continue;
        }
        if (!create_unit(f.player, f.planet, f.type))
            note(diagnostics, "galactic: starting force " + rules_->types[f.type].name + " has no galactic role");
    }
    starting_join_ = false;
    // First ownership pass (D +0x1c9 = 0 -> owner and control set directly), then the per-player cap
    // (player setup 0x292050).
    for (PlanetIndex i = 0; i < n; ++i)
        if (planets_[i].is_planet) apply_ownership(i, derive_owner(i));
    recompute_credit_caps();
    // GRC 1.4: the local player (first human, player order [port]) and its Home_Location planet's revealed byte. The
    // other owned planets are revealed by the first pre-step.
    for (size_t i = 0; i < players_.size() && reveal_.local_player == kNoPlayer; ++i)
        if (players_[i].human) reveal_.local_player = static_cast<int32_t>(i);
    if (reveal_.local_player != kNoPlayer && static_cast<size_t>(reveal_.local_player) < setup.players.size()) {
        const PlanetIndex home = setup.players[static_cast<size_t>(reveal_.local_player)].home;
        if (valid_planet(home) && planets_[home].is_planet) planets_[home].revealed = true;
    }
    // mcx4 t07 (MCX4_RE_ANSWERS_GALACTIC Q7.4, 0x28dbe0 at L14, after the owners are set): Corruption_Level_Override puts
    // the first planet of the named type into Racketeering at once (value >= 1; below 1: no corruption), no transition
    // timer, and runs the change effects (0x3f9690 with P = the planet owner: the unlock and the success credit bonus,
    // MCX4_T09_RE_ANSWERS Q1) and the per-planet tactical upgrade records (#68: 0x3f9690 with old type -1, no removal).
    // mcx4 t21 (MCX4_GAL2_RE_ANSWERS Q2) [H]: the override does not test the current type, so a value >= 1 pays the
    // type-3 bonus on every run.
    for (const auto& [planet_type, value] : setup.corruption_level_override)
        for (PlanetIndex i = 0; i < n; ++i)
            if (planets_[i].is_planet && planets_[i].type == planet_type) {
                set_corruption(i, value >= 1 ? kCorruptionRacketeering : kCorruptionNone, planets_[i].owner);
                if (value >= 1) {
                    pay_corruption_bonus(i, kCorruptionRacketeering, planets_[i].owner);
                    corruption_upgrades(i, kCorruptionRacketeering, kCorruptionNone, planets_[i].owner);
                }
                break;
            }
    // mcx4 t21 (Q2) [H]: then each planet's first political update (tick 1 in retail, 0x3fb040 via the planet service
    // 0x3fe1b0; [port] run here at the end of start(), where nothing else happens between the two).
    for (PlanetIndex i = 0; i < n; ++i)
        if (planets_[i].is_planet) first_political_corruption(i);
    // q2f t02 [H]: the mode's frame-0 fiscal cycle runs before the galaxy is built (Q2 traces: no objects at mode frame
    // 0, F fields last 0 / next 1350 / cycle 1 there, credits unchanged until mode frame 1351), so it pays nobody, feeds
    // no AI income tick and rerolls no black-market planet. Only its bookkeeping (GE 1.2 steps 2-4) is left.
    last_cycle_frame_ = 0;
    next_cycle_frame_ = econ::fiscal_period_frames(rules_->constants.fiscal_cycle_seconds);
    cycle_counter_ = 1;
    // the victory records (setup 0x289a90, per player) once the galaxy is built: the first ownership pass above
    // tests nothing anyway (a planet's first owner assignment never does, Q6_T15 "ELIM C").
    set_victory_rules(setup.victory);
    ++reveal_.meta_gen;
    return true;
}

// ---- frame --------------------------------------------------------------------------------------------------

void GalacticSim::attach_particle(ObjectHandle parent, int32_t lifetime) {
    if (!store_->alive(parent)) return;
    // A planet's owner lives on the planet row, not its backing object. Capture it at attachment.
    const PlanetIndex planet = planet_of(parent);
    const int32_t owner = planet == kInvalidPlanet ? store_->owner(parent) : planets_[planet].owner;
    if (!valid_player(owner)) return;
    if (lifetime <= 0) lifetime = 30;  // Same default as the galactic render host.
    constexpr int32_t last = std::numeric_limits<int32_t>::max();
    const int32_t expires = frame_ > last - lifetime ? last : frame_ + lifetime;
    if (expires > frame_) records_.particles.push_back({store_->id(parent), owner, expires});
}

int32_t GalacticSim::attached_particle_count(int32_t player) const {
    int32_t count = 0;
    for (const auto& p : records_.particles)
        if (p.owner == player && store_->alive(store_->find(p.parent))) ++count;
    return count;
}

void GalacticSim::update() {
    sync_starbases();  // no planet keeps a starbase level without its starbase object
    reveal_prestep();  // GRC 1.3: first in the galactic frame, also while paused (step 2 tests the pause)
    if (paused()) {  // 0x4b2360: the pause counter or the story block; mode frame frozen, behaviours not serviced [H]
        // A1_READINGS §31.7: 0x2be640 gates the hero spawn lists (0x3fc750) on the counter alone, so they run
        // under the story block only.
        if (pause_ == 0) service_respawns();
        // S10: the conflict tail still runs; the story block's skip of the state machines is the hook's (0x2be640 step 2).
        if (hooks_.conflicts) hooks_.conflicts->on_service_tail();
        return;
    }
    // 1. Object services, newest registered first; only objects registered before the loop [M].
    const std::span<const ObjectHandle> serviced = store_->serviced();
    thread_local std::vector<ObjectHandle> order;
    order.assign(serviced.rbegin(), serviced.rend());
    // Owner derivation is pure per planet. When no fleet services after a planet (always the case once the
    // planets are created first), fleets run first and the derivation can fan out; else stay interleaved.
    bool split = true, seen_planet = false;
    for (ObjectHandle h : order) {
        if (planet_of(h) != kInvalidPlanet) seen_planet = true;
        else if (fleet_of(h) != kNoFleet && seen_planet) split = false;
    }
    if (split) {
        for (ObjectHandle h : order) {
            const uint32_t f = fleet_of(h);
            if (f != kNoFleet && store_->alive(h)) service_fleet(f);
        }
        const uint32_t n = static_cast<uint32_t>(planets_.size());
        pf_(n, 8, [this](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i)
                derived_[i].owner = planets_[i].is_planet ? derive_owner(i) : kNoPlayer;
        });
        // A planet's derivation reads only its own structures / surface / starbase / queues / orbit / owner / destroyed
        // flag, which no other planet's ownership or production step touches, plus the story Political_Control stat and
        // the players' factions, which no planet step writes, so the precomputed owners stay valid while interleaved.
        for (ObjectHandle h : order) {
            const PlanetIndex p = planet_of(h);
            if (p == kInvalidPlanet || !store_->alive(h)) continue;
            expire_visibility(p);    // GRC 2.4 (0x285e40 in the planet service)
            complete_corruption(p);  // GRC 4.4 (0x3fc5b0) [port order: before the ownership step]
            apply_ownership(p, derived_[p].owner);
            planet_production(p);
            service_income_abilities(p);  // P4 sim
            service_planet_bonuses(p);    // galab §4 / §5
        }
    } else {
        for (ObjectHandle h : order) {
            if (!store_->alive(h)) continue;
            const uint32_t f = fleet_of(h);
            if (f != kNoFleet) {
                service_fleet(f);
                continue;
            }
            const PlanetIndex p = planet_of(h);
            if (p == kInvalidPlanet) continue;
            expire_visibility(p);    // GRC 2.4
            complete_corruption(p);  // GRC 4.4
            apply_ownership(p, derive_owner(p));
            planet_production(p);
            service_income_abilities(p);  // P4 sim
            service_planet_bonuses(p);    // galab §4 / §5
        }
    }
    // 2. P4 sim: the planets' hero spawn lists (0x3fc750, P4 6.2), planet row order [inferred].
    service_respawns();
    // 3. delayed creations + deferred-delete flush.
    store_->update(static_cast<uint32_t>(frame_), {});
    // S10: conflict processing at the end of the GOM service (BATTLE_TRANSITIONS §1.4).
    if (hooks_.conflicts) hooks_.conflicts->on_service_tail();
    // 4. fiscal cycle [H].
    if (next_cycle_frame_ <= frame_) fiscal_cycle();
    // q6 t21 (Q6_T15 "ELIM C", galactic tick 0x4b2ef0) [H]: Kill_Enemy_Leader every 30 frames, every player in order,
    // first pass wins. [port] on frames that are multiples of 30, after the fiscal cycle (the phase is not recorded).
    if (frame_ % 30 == 0) victory_tests({VictoryCondition::KillEnemyLeader});
    // 5. T12: the mode frame advances.
    ++frame_;
    std::erase_if(records_.particles, [this](const auto& p) {
        return p.expires <= frame_ || !store_->alive(store_->find(p.parent));
    });
}

// ---- commands -----------------------------------------------------------------------------------------------

RejectReason GalacticSim::handle_command(uint64_t /*tick*/, const commands::Command& cmd) {
    if (cmd.header.player > 0xFFu) return RejectReason::InvalidPlayer;  // galactic player ids are uint8_t (sim guard)
    return execute(static_cast<uint8_t>(cmd.header.player), cmd.payload);
}

RejectReason GalacticSim::execute(uint8_t player_id, const commands::EventData& ev) {
    using commands::EventType;
    const int32_t player = player_id;
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    auto planet_by_id = [this](uint32_t id) {
        return id == commands::kNoObject ? kInvalidPlanet : planet_of(store_->find(static_cast<objects::ObjectId>(id)));
    };
    auto fleet_by_id = [this](uint32_t id) {
        return id == commands::kNoObject ? kNoFleet : fleet_of(store_->find(static_cast<objects::ObjectId>(id)));
    };
    switch (ev.type()) {
    case EventType::MoveObjectToObject: {
        const uint32_t f = fleet_by_id(ev.u("object"));
        const PlanetIndex p = planet_by_id(ev.u("target"));
        if (f == kNoFleet) {
            // The HUD drags single units off their fleet (galactic_hud.hpp): a member of the issuer's idle fleet in orbit
            // is split off into a fleet of its own that then moves (a lone member moves its fleet).
            if (paused()) return RejectReason::NotAllowed;  // splitting is a fleet-management change (COMMANDS 6.2)
            if (p == kInvalidPlanet) return RejectReason::InvalidTarget;
            const ObjectHandle unit = ev.u("object") == commands::kNoObject ? ObjectHandle{} : store_->find(static_cast<objects::ObjectId>(ev.u("object")));
            const uint32_t from = static_cast<bool>(unit) ? fleet_containing(unit) : kNoFleet;
            if (from == kNoFleet) return RejectReason::InvalidUnit;
            if (fleets_[from].owner != player) return RejectReason::NotOwner;
            if (fleets_[from].moving || fleets_[from].planet == kInvalidPlanet) return RejectReason::NotAllowed;
            const PlanetIndex origin = fleets_[from].planet;
            if (p == origin) return RejectReason::None;  // dropped on its own planet
            if (fleets_[from].contents.size() == 1) return move_fleet(player, from, p);
            std::vector<ObjectHandle>& src = fleets_[from].contents;
            const size_t at = static_cast<size_t>(std::find(src.begin(), src.end(), unit) - src.begin());
            const uint8_t carried = fleets_[from].carried[at];
            src.erase(src.begin() + static_cast<std::ptrdiff_t>(at));
            fleets_[from].carried.erase(fleets_[from].carried.begin() + static_cast<std::ptrdiff_t>(at));
            const uint32_t nf = create_fleet(player, origin);
            fleets_[nf].contents.push_back(unit);
            fleets_[nf].carried.push_back(carried);
            fleet_member_joined(nf, unit);
            const RejectReason r = move_fleet(player, nf, p);
            if (r != RejectReason::None) {  // put it back where it was
                fleets_[nf].contents.clear();
                fleets_[nf].carried.clear();
                kill_fleet(nf);
                fleets_[from].contents.insert(fleets_[from].contents.begin() + static_cast<std::ptrdiff_t>(at), unit);
                fleets_[from].carried.insert(fleets_[from].carried.begin() + static_cast<std::ptrdiff_t>(at), carried);
                fleet_member_joined(from, unit);
            }
            return r;
        }
        if (p == kInvalidPlanet) return RejectReason::InvalidTarget;
        return move_fleet(player, f, p);
    }
    case EventType::MoveThroughObjects: {
        if (paused()) return RejectReason::NotAllowed;  // A2 galactic: COMMANDS §6.2 battle-pending block
        const uint32_t f = fleet_by_id(ev.u("object"));
        if (f == kNoFleet) return RejectReason::InvalidUnit;
        std::vector<PlanetIndex> path;
        for (uint32_t id : ev.ids("waypoints")) {
            const PlanetIndex p = planet_by_id(id);
            if (p == kInvalidPlanet) return RejectReason::InvalidTarget;
            path.push_back(p);
        }
        // mcx4 t05 (MCX4_RE_ANSWERS_GALACTIC Q5.1, 0x3c4460): the route toll of a corruption faction's multi-hop move.
        // More than the mover's credits (float compare): the move is dropped (retail posts a refusal message). Else the
        // mover pays the total and each planet owner receives its share (Add_Credits, notify 0). [port] the toll is taken
        // only once the move is accepted (retail's charge before an invalid path was not traced); the payees are paid
        // in ascending player order (retail's per-player tally order was not recorded).
        std::vector<PlanetIndex> full = path;
        if (full.empty() || full.front() != fleets_[f].planet) full.insert(full.begin(), fleets_[f].planet);
        std::vector<std::pair<int32_t, int32_t>> payees;
        const int32_t toll = route_toll(player, f, full, &payees);
        if (toll > 0 && static_cast<float>(toll) > players_[static_cast<size_t>(player)].account.credits) return RejectReason::CannotAfford;
        const RejectReason moved = move_fleet_path(player, f, path);
        if (moved != RejectReason::None || toll <= 0) return moved;
        add_credits(player, -static_cast<float>(toll), false);
        std::sort(payees.begin(), payees.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (size_t i = 0; i < payees.size();) {
            int32_t sum = 0;
            size_t j = i;
            for (; j < payees.size() && payees[j].first == payees[i].first; ++j) sum += payees[j].second;
            if (valid_player(payees[i].first) && sum != 0) add_credits(payees[i].first, static_cast<float>(sum), false);
            i = j;
        }
        return moved;
    }
    case EventType::Production: {
        const PlanetIndex p = planet_by_id(ev.u("location"));
        if (p == kInvalidPlanet) return RejectReason::InvalidTarget;
        if (ev.u("cancel") != 0) return cancel(player, p, ev.u("queue"), ev.u("index"), true);
        return enqueue(player, p, ev.u("type_index"));
    }
    case EventType::Invade: {
        const PlanetIndex p = planet_by_id(ev.u("planet"));
        if (p == kInvalidPlanet) return RejectReason::InvalidTarget;
        // InvadeEventClass Execute 0x48ff50 (A1_READINGS §31.2). Prologue gates: the galactic pause / battle-pending
        // counter is raised, or a story-linked battle is pending and the local player is in a queued conflict (0x2b0350).
        // The AI's task-force invasions do not come here: GalacticTaskForce.Invade 0x6ce600 calls Land_Invade (invade())
        // directly. Then only the issuer's own units land. A list whose units are all dropped lands nothing (an empty
        // list given to invade() would mean "all of the player's units").
        if (paused()) return RejectReason::NotAllowed;
        // STY1 (STORY_REWARDS_GALACTIC §1.7 / §3.1): the story's invasion locks refuse the command path; the story's own
        // INVADE_PLANET reward is exempt. DISABLE_DIRECT_INVASION's reader was not found in retail [L]: refused here.
        if (!story_.gates.script_invade && (story_.gates.direct_invasion_disabled || story_.gates.has(p, StoryGates::kNoInvasion)))
            return RejectReason::NotAllowed;
        const std::vector<uint32_t>& ids = ev.ids("units");
        std::vector<ObjectHandle> units;
        for (uint32_t id : ids) {
            const ObjectHandle h = store_->find(static_cast<objects::ObjectId>(id));
            if (store_->alive(h) && store_->owner(h) == player) units.push_back(h);
        }
        if (!ids.empty() && units.empty()) return RejectReason::NotOwner;
        return invade(player, p, units);
    }
    case EventType::FleetManagement:
        return fleet_management(player, ev);
    case EventType::SpecialAbility:  // P4 sim: kinds 1 / 4 / 5 / 7 (kind 6 and others: Unhandled -> host hooks)
        return special_command(player, ev);
    case EventType::GalacticSell: {  // #191 (command 46, execute 0x5327a0): any object found by id, no owner check
        const uint32_t id = ev.u("object");
        return sell(player, id == commands::kNoObject ? ObjectHandle{} : store_->find(static_cast<objects::ObjectId>(id)));
    }
    case EventType::SetMarkerID: {  // ui4 t13 (COMMANDS kind 53, execute 0x5b0660): any object found by id, no owner check
        const ObjectHandle h = store_->find(static_cast<objects::ObjectId>(ev.u("object")));
        if (!store_->alive(h)) return RejectReason::InvalidUnit;
        set_object_marker(store_->id(h), static_cast<int32_t>(ev.u("marker")));
        return RejectReason::None;
    }
    case EventType::SetGUIIndex:  // #515 (COMMANDS kind 56, execute 0x5b12a0): the fleet-lead flag
        return set_gui_index(player, store_->find(static_cast<objects::ObjectId>(ev.u("object"))), ev.u("index"));
    case EventType::PortExtension: {  // [port: Gabriel] fleet and ship names (src/object_names.cpp)
        if (ev.u("subtype") != commands::kRenameSubtype) return RejectReason::Unhandled;
        commands::ObjectId id = commands::kNoObject;
        std::string name;
        if (!commands::read_rename_event(ev, id, name)) return RejectReason::Malformed;
        const ObjectHandle h = id == commands::kNoObject ? ObjectHandle{} : store_->find(static_cast<objects::ObjectId>(id));
        return rename(player, h, name);
    }
    default:
        return RejectReason::Unhandled;
    }
}

// FleetManagement (FleetOp): GalacticSim::fleet_management in src/ai_hooks.cpp (A2 galactic; was the P host block).

}  // namespace alamo::galactic
