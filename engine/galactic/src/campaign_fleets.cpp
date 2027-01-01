#include "alamo/galactic/campaign.hpp"

#include <algorithm>
#include <span>
#include <utility>

namespace alamo::galactic {

// ---- fleets -------------------------------------------------------------------------------------------------

RejectReason GalacticSim::order_path(int32_t player, PlanetIndex source, PlanetIndex destination, bool hidden,
                                     std::vector<PlanetIndex>& path) {
    if (!valid_planet(destination)) return RejectReason::InvalidTarget;
    if (story_.gates.has(destination, StoryGates::kRestricted)) return RejectReason::NotAllowed;  // SET_PLANET_RESTRICTED (STY1)
    // The AI chose its hop under its own request and only names the planet here: any route will do.
    const PathRequest req = players_[static_cast<size_t>(player)].human ? PathRequest::for_player_order(source, destination, hidden)
                                                                         : PathRequest::for_fleet_move_mode(source, destination, 5);
    const PlayerView view = player_view(player, true);
    return find_fleet_path(graph_, view, req, scratch_, path) ? RejectReason::None : RejectReason::InvalidTarget;
}

RejectReason GalacticSim::move_fleet(int32_t player, uint32_t fleet, PlanetIndex destination) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (fleet >= fleets_.size() || !fleets_[fleet].alive) return RejectReason::InvalidUnit;
    FleetState& f = fleets_[fleet];
    if (f.owner != player) return RejectReason::NotOwner;
    if (f.moving || f.planet == kInvalidPlanet) return RejectReason::NotAllowed;  // GE 3.1 step 1 [H]
    std::vector<PlanetIndex> path;
    if (const RejectReason r = order_path(player, f.planet, destination, hidden(f.object), path); r != RejectReason::None) return r;
    return begin_move(fleet, std::move(path));
}

RejectReason GalacticSim::move_fleet_path(int32_t player, uint32_t fleet, std::span<const PlanetIndex> path) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (fleet >= fleets_.size() || !fleets_[fleet].alive) return RejectReason::InvalidUnit;
    FleetState& f = fleets_[fleet];
    if (f.owner != player) return RejectReason::NotOwner;
    if (f.moving || f.planet == kInvalidPlanet) return RejectReason::NotAllowed;
    std::vector<PlanetIndex> p(path.begin(), path.end());
    if (p.empty() || p.front() != f.planet) p.insert(p.begin(), f.planet);
    if (p.size() > 1 && story_.gates.has(p.back(), StoryGates::kRestricted)) return RejectReason::NotAllowed;  // as in order_path
    for (size_t i = 0; i + 1 < p.size(); ++i) {
        if (!valid_planet(p[i + 1])) return RejectReason::InvalidTarget;
        bool adjacent = false;
        for (uint32_t e = graph_.edge_begin(p[i]); e < graph_.edge_end(p[i]); ++e)
            if (graph_.neighbour(e) == p[i + 1]) adjacent = true;
        if (!adjacent) return RejectReason::InvalidTarget;
    }
    return begin_move(fleet, std::move(p));
}

RejectReason GalacticSim::move_fleet_direct(int32_t player, uint32_t fleet, PlanetIndex destination) {
    // BATTLE_TRANSITIONS §3.3a [H]: 0x2ba6c0 builds the path [P, destination] and hands it to the move-order handler
    // 0x39f380 -> departure 0x431c80 (GE 3.1). No A* / trade-route test: the hop is a straight line; depart_hop gives
    // it the route factor only when the two planets are joined (0x3f7b30), otherwise 1.0 (GE 3.2).
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (fleet >= fleets_.size() || !fleets_[fleet].alive) return RejectReason::InvalidUnit;
    const FleetState& f = fleets_[fleet];
    if (f.owner != player) return RejectReason::NotOwner;
    if (f.moving || f.planet == kInvalidPlanet) return RejectReason::NotAllowed;  // GE 3.1 step 1
    if (!valid_planet(destination)) return RejectReason::InvalidTarget;
    if (destination == f.planet) return RejectReason::NotAllowed;  // destination = current planet: stays
    return begin_move(fleet, {f.planet, destination});            // base speed 0 -> NotAllowed, stays in orbit
}

float GalacticSim::departure_speed(std::span<const ObjectHandle> units, std::vector<uint8_t>& carried,
                                   std::vector<uint32_t>& stay) const {
    // 2. carrier simulation [M split, L fill order]: holds = sum of Squadron_Capacity; non-hyperspace
    // squadrons by cost (descending), then hyperspace squadrons by speed (ascending) take one slot each;
    // non-hyperspace squadrons that do not fit stay behind in a new fleet.
    carried.assign(units.size(), 0);
    int32_t holds = 0;
    std::vector<uint32_t> nonhs, hs;
    for (uint32_t i = 0; i < units.size(); ++i) {
        const TypeInfo& t = rules_->types[store_->type(units[i])];
        holds += t.squadron_capacity;
        if (t.kind == UnitKind::Squadron) (t.hyperspace ? hs : nonhs).push_back(i);
    }
    auto ti = [this, units](uint32_t i) -> const TypeInfo& { return rules_->types[store_->type(units[i])]; };
    std::stable_sort(nonhs.begin(), nonhs.end(), [&](uint32_t a, uint32_t b) { return ti(a).build_cost > ti(b).build_cost; });
    std::stable_sort(hs.begin(), hs.end(), [&](uint32_t a, uint32_t b) { return ti(a).hyperspace_speed < ti(b).hyperspace_speed; });
    stay.clear();
    for (uint32_t i : nonhs) {
        if (holds > 0) {
            carried[i] = 1;
            --holds;
        } else {
            stay.push_back(i);
        }
    }
    for (uint32_t i : hs)
        if (holds > 0) {
            carried[i] = 1;
            --holds;
        }
    // 3. base speed = min Hyperspace_Speed over hyperspace-capable, not carried members [H]. OI galactic (SG 1.7):
    // a company counts with its transport type (transports are not looked through).
    float slowest = 0.0f;
    bool any = false;
    for (size_t i = 0; i < units.size(); ++i) {
        const TypeInfo& t = rules_->types[travel_type(units[i])];
        if (!t.hyperspace || carried[i]) continue;
        slowest = any ? std::min(slowest, t.hyperspace_speed) : t.hyperspace_speed;
        any = true;
    }
    return any ? slowest : 0.0f;
}

bool GalacticSim::can_jump(std::span<const ObjectHandle> units) const {
    std::vector<uint8_t> carried;
    std::vector<uint32_t> stay;
    return departure_speed(units, carried, stay) > 0.0f;
}

RejectReason GalacticSim::begin_move(uint32_t fleet, std::vector<PlanetIndex> path) {
    if (path.size() < 2) return RejectReason::None;  // already there
    const PlanetIndex origin = path[0];
    float slowest;
    {
        FleetState& f = fleets_[fleet];
        std::vector<uint32_t> stay;
        slowest = departure_speed(f.contents, f.carried, stay);
        if (!stay.empty() && stay.size() < f.contents.size()) {
            std::sort(stay.begin(), stay.end());
            std::vector<ObjectHandle> left;
            for (uint32_t i : stay) left.push_back(f.contents[i]);
            for (size_t k = stay.size(); k-- > 0;) {
                f.contents.erase(f.contents.begin() + static_cast<std::ptrdiff_t>(stay[k]));
                f.carried.erase(f.carried.begin() + static_cast<std::ptrdiff_t>(stay[k]));
            }
            const int32_t owner = f.owner;
            const uint32_t nf = create_fleet(owner, origin);  // may reallocate fleets_
            for (ObjectHandle h : left) {
                fleets_[nf].contents.push_back(h);
                fleets_[nf].carried.push_back(0);
                fleet_member_joined(nf, h);
            }
        }
    }
    FleetState& f = fleets_[fleet];
    if (!(slowest > 0.0f)) return RejectReason::NotAllowed;  // cannot jump
    // 4. v0 = s * Hyperspace_Speed_Factor * M (SG 2.1) [H]; M = 1.0 [port] (strategic.cpp).
    f.base_speed = econ::base_speed(slowest, faction_of(f.owner).hyperspace_speed_factor, fleet_speed_multiplier());
    f.path = std::move(path);
    f.path_index = 1;
    depart_hop(fleet, origin, f.path[1], true);
    // 7. piracy (FoC) [H]: Piracy-corrupted origin, a corrupting player not allied with the mover, the fleet not
    // stealthed (0x3a9760, OI galactic SG 2.2).
    PlanetState& o = planets_[origin];
    FleetState& g = fleets_[fleet];
    if (o.corruption == kCorruptionPiracy && valid_player(o.corrupting_player) && o.corrupting_player != g.owner &&
        !hidden(g.object)) {
        float value = 0.0f;
        for (ObjectHandle m : g.contents) value += rules_->types[store_->type(m)].piracy_value;
        o.piracy_pool += value;
    }
    return RejectReason::None;
}

void GalacticSim::depart_hop(uint32_t fleet, PlanetIndex from, PlanetIndex to, bool leave_orbit) {
    FleetState& f = fleets_[fleet];
    // 5. hop factor R (0x397470) and 6. hop speed [H].
    // bkg3 b0115 [H]: the link gate uses the listed route, the factor the lowest-CRC TradeRoute joining the two planet
    // types (GalacticRules::hop_routes; the listed route when the rules carry no table).
    const uint32_t r = route_between(from, to);
    float route_hs = 0.0f;
    if (r != kNoRoute) {
        const GalacticRules::HopRoute* h = rules_->find_hop_route(map_.planets.name_crc[from], map_.planets.name_crc[to]);
        route_hs = h ? h->hs : map_.routes.hs_speed_factor[r];
    }
    const float r_factor = econ::hop_factor(benefits(f.owner), corrupted(from), corrupted(to), r != kNoRoute, route_hs,
                                            rules_->constants.corruption_hyperspace_bonus);
    f.hop_speed = econ::hop_speed(f.base_speed, r_factor);
    f.from = from;
    f.to = to;
    f.moving = true;
    ++reveal_.force_gen;
    if (leave_orbit && emit_events_) {
        GalacticEvent ev;
        ev.kind = GalacticEventKind::FleetDeparted;
        ev.fleet = fleet;
        ev.object = static_cast<int32_t>(store_->id(f.object));
        ev.player = f.owner;
        ev.planet = from;
        ev.other_planet = to;
        emit(ev);
    }
    if (leave_orbit) remove_from_orbit(from, fleet);
    f.planet = kInvalidPlanet;
    if (leave_orbit) {
        // The origin's production is re-evaluated with its current levels (0x4358c0) [H].
        reevaluate_queue(from, kGroundQueue, ground_base_level(from));
        reevaluate_queue(from, kSpaceQueue, planets_[from].starbase_level);
    }
}

void GalacticSim::service_fleet(uint32_t fleet) {
    FleetState& f = fleets_[fleet];
    if (!f.alive || !f.moving) return;
    // Turning toward the target is not modelled: the facing snaps to the hop direction [M].
    const bool arrived = econ::fleet_step(f.position, planets_[f.to].position, f.hop_speed, &f.facing);
    store_->set_position(f.object, f.position);
    store_->set_facing(f.object, f.facing);
    if (arrived) arrive(fleet);
}

bool GalacticSim::orbit_conflict(PlanetIndex planet, uint32_t fleet) const {
    // Orbit entry (0x4338d0, A2K_T08_RE_ANSWERS Q1.1): only visible fleets can start a conflict.
    if (hidden(fleets_[fleet].object)) return false;
    const int32_t mover = fleets_[fleet].owner;
    const PlanetState& p = planets_[planet];
    if (p.starbase_level > 0 && hostile(p.starbase_owner, mover)) return true;
    return hostile_visible_in_orbit(planet, mover);
}

void GalacticSim::merge_fleet(uint32_t from, uint32_t into) {
    FleetState& a = fleets_[from];
    FleetState& b = fleets_[into];
    for (size_t i = 0; i < a.contents.size(); ++i) {
        b.contents.push_back(a.contents[i]);
        b.carried.push_back(0);
        fleet_member_joined(into, a.contents[i]);
    }
    a.contents.clear();
    a.carried.clear();
    kill_fleet(from);  // (merge_fleets event: notification only)
}

void GalacticSim::arrive(uint32_t fleet) {
    FleetState& f = fleets_[fleet];
    const PlanetIndex at = f.to, prev = f.from;
    PlanetState& p = planets_[at];
    f.moving = false;
    ++reveal_.force_gen;
    const bool intermediate = f.path_index + 1 < f.path.size();
    auto notify = [&](GalacticEventKind kind, uint32_t index, int32_t reason) {
        if (!emit_events_) return;
        const FleetState& arriving = fleets_[index];
        GalacticEvent ev;
        ev.kind = kind;
        ev.fleet = index;
        ev.object = static_cast<int32_t>(store_->id(arriving.object));
        ev.player = arriving.owner;
        ev.planet = at;
        ev.other_planet = arriving.from;
        ev.value = reason;
        emit(ev);
    };
    // 1. inaccessible planet (0x569980) [H]: on the way the fleet flies past it without entering its orbit (#2287); as the
    // destination it turns the fleet back to the previous hop, which stops there.
    if (is_planet_hidden(at) && (!players_[static_cast<size_t>(f.owner)].human || !p.in_battle)) {
        if (intermediate) {
            ++f.path_index;
            depart_hop(fleet, at, f.path[f.path_index], false);
            return;
        }
        notify(GalacticEventKind::FleetBounced, fleet, 0);
        f.path = {at, prev};
        f.path_index = 1;
        depart_hop(fleet, at, prev, false);
        return;
    }
    // 2. enter orbit.
    f.planet = at;
    p.orbit.push_back(fleet);
    const bool conflict = orbit_conflict(at, fleet);
    const bool pass = intermediate && (!conflict || benefits(f.owner));
    notify(GalacticEventKind::FleetArrived, fleet, pass ? kArrivePassThrough : intermediate ? kArriveIntercepted : kArriveFinal);
    // 3. intermediate hop: continue unless intercepted; Underworld (benefits from corruption) runs through [H].
    if (pass) {
        ++f.path_index;
        depart_hop(fleet, at, f.path[f.path_index], true);
        return;
    }
    // 4. final hop or stopped (0x56a1e0, A2K_T08_RE_ANSWERS Q1.3) [H]: speed 0, path cleared; the fleet takes a slot of
    // its own and merges only for a requested slot.
    const auto stop = [](FleetState& fl) {
        fl.moving = false;
        fl.hop_speed = 0.0f;
        fl.path.clear();
        fl.path_index = 0;
        fl.want_planet = kInvalidPlanet;
        fl.want_slot = -1;
    };
    const auto auto_slot = [&](uint32_t index) {
        FleetState& fl = fleets_[index];
        for (int32_t s : {1, 2, 0})
            if (slot_occupant(at, fl.owner, s, index) == kNoFleet) {
                fl.slot = static_cast<int8_t>(s);
                return;
            }
        fl.slot = 0;
    };
    const int32_t mover = f.owner;
    // Fleet data +0x90 is set only by a galaxy-map drop (FleetManagement op 8, Playtest 3 t07).
    const int32_t want = f.want_planet == at ? f.want_slot : -1;
    stop(f);
    if (conflict) {
        // #1617, 0x569700: gather both owners' fleets whose current and final destinations match,
        // regardless of distance. Slot -2 ignores merge requests. Only hidden fleets raise another
        // story entry when 0x4338d0 suppresses conflict initiation.
        for (const ObjectHandle h : store_->find_all_of_type(store_->type(f.object))) {
            const uint32_t other = fleet_of(h);
            if (other == kNoFleet || other == fleet) continue;
            FleetState& incoming = fleets_[other];
            if (!incoming.moving || incoming.to != at || incoming.path.empty() || incoming.path.back() != at) continue;
            if (incoming.owner != mover && incoming.owner != p.owner) continue;
            incoming.position = p.position;
            store_->set_position(h, p.position);
            incoming.planet = at;
            p.orbit.push_back(other);
            stop(incoming);
            auto_slot(other);
            if (hidden(h)) notify(GalacticEventKind::FleetArrived, other, kArriveFinal);
        }
        auto_slot(fleet);
        settle_slots(at);
        if (hooks_.conflicts) hooks_.conflicts->on_space_conflict(at, mover);
        return;
    }
    // Merge partner (no conflict, requested slot 1 or 2 only): the first fleet in orbit order holding that slot (0x3f9370,
    // any owner); merged (0x433dd0) only when it has the same owner. No request or a conflict never merges.
    // #1838: at a requested slot 0 retail raises "merge_fleets", lets the owner's fleets share the slot, shows them as one
    // and merges them on their next use (0x3d5050). [port] merged on arrival, because a port slot holds one fleet: the
    // player sees one fleet there and orders it as one in both (tier 1 outcome; the count of fleet objects is tier 3).
    uint32_t into = want == 0 ? slot_occupant(at, mover, 0, fleet) : kNoFleet;
    if (want == 1 || want == 2) {
        for (uint32_t g : p.orbit) {
            const FleetState& o = fleets_[g];
            if (g == fleet || !o.alive || o.moving || o.slot != want) continue;
            if (o.owner == mover) into = g;
            break;
        }
    }
    if (into != kNoFleet) {
        merge_fleet(fleet, into);
        return;
    }
    // Slot (0x3f7d70): a free requested slot when one was asked for [port: Playtest 3 t07]; otherwise the first of
    // 1, 2, 0 that no other fleet of the owner holds there, and slot 0 (shared) when all three are held [H].
    if (want < 0 || !place_in_slot(fleet, want)) auto_slot(fleet);
    settle_slots(at);
}

}  // namespace alamo::galactic
