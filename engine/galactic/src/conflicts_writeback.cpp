#include "alamo/galactic/conflicts.hpp"
#include "galactic_records.hpp"
#include "alamo/core/sim_crc.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

namespace alamo::galactic {

// ---- write-back helpers ----

// OI galactic: TACTICAL_GAPS 4.5 finders. filter 0 = 0x2a9dd0 orbit controller, 1 = 0x2aa400 ground-base / starbase owner,
// 2 = 0x2a9ee0 neutral owner [M], 3 = 0x2a8dd0 any planet.
PlanetIndex ConflictManager::nearest_planet(PlanetIndex from, PlanetIndex exclude, int32_t filter, int32_t player) const {
    const auto& planets = sim_->planets();
    const auto& store = sim_->store();
    if (from >= planets.size()) return kInvalidPlanet;
    const Vec3 o = planets[from].position;
    const auto controller = [&](const PlanetState& p) {  // 0x3f9270
        if (p.starbase_level > 0) return p.starbase_owner;
        for (uint32_t f : p.orbit) {
            const FleetState& fl = sim_->fleets()[f];
            if (!fl.alive || fl.moving) continue;
            for (ObjectHandle m : fl.contents)
                if (store.alive(m) && unit_power(m) > 0.0f) return fl.owner;
        }
        return kNoPlayer;  // fleets in transit are not in an orbit list in the port
    };
    const auto ground_owner = [&](const PlanetState& p) {
        for (ObjectHandle s : p.structures)
            if (sim_->is_live_ground_structure(s)) return store.owner(s);
        return kNoPlayer;
    };
    PlanetIndex best = kInvalidPlanet;
    double best_d = 0.0;
    for (size_t k = planets.size(); k-- > 0;) {  // the all-objects list, newest first = reverse creation (row) order
        const PlanetIndex i = static_cast<PlanetIndex>(k);
        const PlanetState& p = planets[i];
        if (!p.is_planet || i == exclude || p.owner == kNoPlayer) continue;
        bool pass = true;
        switch (filter) {
        case 0: pass = controller(p) == player; break;
        case 1: pass = ground_owner(p) == player || p.starbase_owner == player; break;
        case 2: {
            const uint32_t f = sim_->players()[static_cast<size_t>(p.owner)].faction;
            pass = f < sim_->rules().factions.size() && sim_->rules().factions[f].is_neutral;
            break;
        }
        default: break;
        }
        if (!pass) continue;
        const double dx = static_cast<double>(p.position.x) - static_cast<double>(o.x);
        const double dy = static_cast<double>(p.position.y) - static_cast<double>(o.y);
        const double dz = static_cast<double>(p.position.z) - static_cast<double>(o.z);
        const double d = dx * dx + dy * dy + dz * dz;
        if (best == kInvalidPlanet || d < best_d) {
            best = i;
            best_d = d;
        }
    }
    return best;
}

PlanetIndex ConflictManager::retreat_destination(int32_t player, PlanetIndex from) const {
    for (int32_t f = 0; f < 4; ++f) {  // 0x2ba6c0: dd0 -> 400 -> ee0 -> 8dd0, excluding the battle planet
        const PlanetIndex p = nearest_planet(from, from, f, player);
        if (p != kInvalidPlanet) return p;
    }
    return kInvalidPlanet;
}

PlanetIndex ConflictManager::retreat_destination_ground(int32_t player, PlanetIndex from, bool flag) const {
    const int32_t order[4] = {flag ? 1 : 0, flag ? 0 : 1, 2, 3};
    for (int32_t k = 0; k < 4; ++k) {
        const PlanetIndex p = nearest_planet(from, k < 2 ? kInvalidPlanet : from, order[k], player);
        if (p != kInvalidPlanet) return p;
    }
    return kInvalidPlanet;
}

void ConflictManager::retreat_fleets(int32_t player, PlanetIndex planet) {
    // 0x2ba6c0, BATTLE_TRANSITIONS §3.3a [H]: destination = first finder hit (no hit -> P itself: nobody moves). Every
    // fleet of the player in P's orbit (walked last to first, not only the first fleet) gets the two-planet path
    // [P, dest]: one direct hop that ignores trade routes (GalacticSim::move_fleet_direct). A fleet in transit, with
    // base speed 0, or whose destination is its planet is refused and stays in orbit (never destroyed).
    const PlanetIndex dest = retreat_destination(player, planet);
    if (dest == kInvalidPlanet || dest == planet) return;
    const std::vector<uint32_t> fleets = sim_->fleets_at(planet, player);  // snapshot: split-off fleets are not walked
    for (size_t k = fleets.size(); k-- > 0;) {
        const uint32_t f = fleets[k];
        if (f >= sim_->fleets().size() || !sim_->fleets()[f].alive || sim_->fleets()[f].moving) continue;
        if (sim_->move_fleet_direct(player, f, dest) == RejectReason::None) sim_->notify_retreat(sim_->fleets()[f].object);  // signal 0x1b
    }
}

void ConflictManager::retreat_ground(int32_t player, PlanetIndex planet, const std::vector<ObjectHandle>& units) {
    const uint32_t f = sim_->lift_into_new_fleet(player, planet, units);  // up into orbit (transports)
    if (f == kNoFleet) return;
    const PlanetIndex dest = retreat_destination_ground(player, planet);
    if (dest == kInvalidPlanet || dest == planet) return;  // the player controls the orbit: the units stay up there
    if (sim_->move_fleet(player, f, dest) == RejectReason::None)
        for (const ObjectHandle u : sim_->fleets()[f].contents) sim_->notify_retreat(u);  // 0x2ba850: signal 0x1b on each unit
}

void ConflictManager::wipe_player(int32_t player) {
    const auto& store = sim_->store();
    for (uint32_t f = 0; f < sim_->fleets().size(); ++f)
        if (sim_->fleets()[f].alive && sim_->fleets()[f].owner == player) sim_->destroy_object(sim_->fleets()[f].object);
    for (PlanetIndex pi = 0; pi < sim_->planets().size(); ++pi) {
        const PlanetState& p = sim_->planets()[pi];
        if (!p.is_planet) continue;
        if (store.alive(p.starbase) && p.starbase_owner == player) sim_->replace_starbase(pi, kNoIndex);
        std::vector<ObjectHandle> kill;
        for (ObjectHandle s : p.structures)
            if (store.alive(s) && store.owner(s) == player) kill.push_back(s);
        for (ObjectHandle s : p.surface)
            if (store.alive(s) && store.owner(s) == player) kill.push_back(s);
        for (ObjectHandle s : kill) sim_->destroy_object(s);
    }
}

void ConflictManager::land_survivors(int32_t attacker, PlanetIndex planet, const std::vector<ObjectHandle>& units) {
    const auto& store = sim_->store();
    const PlanetState& p = sim_->planets()[planet];
    for (ObjectHandle s : p.structures)
        if (sim_->is_live_ground_structure(s) && sim_->is_hostile(store.owner(s), attacker)) return;
    for (ObjectHandle s : p.surface)
        if (store.alive(s) && sim_->is_hostile(store.owner(s), attacker)) return;
    // FoC 0x2a77a6 tests the live surface count before each landing. Pick the first eligible
    // survivors in invasion order and leave the rest in their fleets, including unused reserves.
    const int32_t limit = sim_->rules().constants.max_ground_forces_on_planet;
    int32_t occupied = sim_->surface_forces(planet);
    if (occupied >= limit) return;
    const auto orbit = sim_->fleets_at(planet, attacker);
    std::vector<ObjectHandle> landing;
    for (ObjectHandle u : units) {
        if (!store.alive(u) || sim_->rules().types[store.type(u)].kind != UnitKind::GroundUnit) continue;
        const uint32_t f = sim_->fleet_containing(u, attacker);
        if (std::find(orbit.begin(), orbit.end(), f) == orbit.end() || sim_->fleets()[f].moving) continue;
        if (std::find(landing.begin(), landing.end(), u) != landing.end()) continue;
        landing.push_back(u);
        if (++occupied == limit) break;
    }
    // An empty span requests all troops.
    if (!landing.empty()) sim_->invade(attacker, planet, landing);
}

void ConflictManager::post_results(const ConflictInfo& head, int32_t winner, int32_t loser, int32_t retreat, uint8_t victory) {
    const int32_t kind = head.kind == ConflictKind::Space ? 2 : 1;
    GalacticEvent w;
    w.kind = GalacticEventKind::BattleWon;
    w.planet = head.planet;
    w.player = winner;
    w.other_player = loser;
    w.value = kind;
    w.type = victory;
    sim_->post_event(w);
    GalacticEvent l;
    l.kind = GalacticEventKind::BattleLost;
    l.planet = head.planet;
    l.player = loser;
    l.other_player = winner;
    l.value = kind;
    sim_->post_event(l);
    if (retreat != kNoPlayer) {
        GalacticEvent r;
        r.kind = GalacticEventKind::BattleRetreat;
        r.planet = head.planet;
        r.player = retreat;
        r.value = kind;
        sim_->post_event(r);
    }
    // OI galactic (STRATEGIC_GAPS 1.4): the battle result reaches the mode tick's super-weapon test (victory 3 / 6).
    if (winner != kNoPlayer) sim_->resolve_battle_super_weapon(head.planet, winner);
}

void ConflictManager::rewrite_defenders(int32_t loser, int32_t winner) {
    for (std::vector<ConflictInfo>* q : {&space_q_, &land_q_})
        for (size_t i = 1; i < q->size(); ++i)  // [0] is the conflict being finished
            if ((*q)[i].defender == loser) (*q)[i].defender = winner;
    // The other queue's head is not the active one.
    std::vector<ConflictInfo>& other = active_ == ConflictKind::Space ? land_q_ : space_q_;
    if (!other.empty() && other.front().defender == loser) other.front().defender = winner;
}

// ---- CRC ----

void ConflictManager::hash(StateHasher& h) const {
    records::Hasher rec(h, sim_->store());  // the save's field lists (galactic_records.hpp)
    for (const std::vector<ConflictInfo>* q : {&space_q_, &land_q_}) {
        h.u32(static_cast<uint32_t>(q->size()));
        for (const ConflictInfo& c : *q) records::visit(rec, c);
    }
    h.value(static_cast<int8_t>(state_));
    h.u8(static_cast<uint8_t>(active_));
    h.u64(tick_);
    h.u64(timer_start_);
    h.boolean(force_);
    h.i32(retreating_);
    h.i32(pause_held_);
    h.boolean(has_choice_);
    h.u8(static_cast<uint8_t>(choice_));
    h.u32(static_cast<uint32_t>(planet_map_.size()));
    for (const std::string& m : planet_map_) h.str(m);
    h.u32(static_cast<uint32_t>(log_.size()));
    for (const ConflictLogEntry& e : log_) records::visit(rec, e);
    last_ar_.hash(h);
}

void ConflictManager::register_crc(CrcRegistry& registry, const std::string& name) const {
    registry.add(name, [this](StateHasher& h) { hash(h); });
}

}  // namespace alamo::galactic
