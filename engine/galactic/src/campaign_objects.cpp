#include "alamo/galactic/campaign.hpp"

#include <algorithm>
#include <utility>

#include "alamo/objects/behaviors.hpp"

namespace alamo::galactic {

using objects::SpawnParams;
namespace beh = objects::beh;

namespace {

template <class T>
void erase_value(std::vector<T>& v, const T& x) {
    v.erase(std::remove(v.begin(), v.end(), x), v.end());
}

}  // namespace

// ---- objects -------------------------------------------------------------------------------------------------

ObjectHandle GalacticSim::spawn(int32_t player, PlanetIndex planet, uint32_t type, ObjectHandle container) {
    SpawnParams sp;
    sp.type = type;
    sp.owner = player;
    sp.position = planets_[planet].position;
    sp.container = container;
    last_spawn_ = store_->create(sp);
    oi_on_spawn(last_spawn_);  // OI galactic: Galactic_Automatic stealth from creation (SG 2.2)
    return last_spawn_;
}

bool GalacticSim::create_unit(int32_t player, PlanetIndex planet, uint32_t type) {
    invalidate_query_memo();
    PlanetState& p = planets_[planet];
    const TypeInfo& t = rules_->types[type];
    switch (t.kind) {
    case UnitKind::StarBase: {
        if (store_->alive(p.starbase)) {  // an upgrade replaces the base
            set_paid_cost(p.starbase, 0.0f);  // #191: the old base's record goes with it
            store_->destroy(p.starbase);
        }
        p.starbase = spawn(player, planet, type, p.object);
        p.starbase_level = t.base_level;
        p.starbase_owner = player;
        if (records_.unit_planet_hint.size() <= p.starbase.slot())
            records_.unit_planet_hint.resize(static_cast<size_t>(p.starbase.slot()) + 1, kInvalidPlanet);
        records_.unit_planet_hint[p.starbase.slot()] = planet;
        ++reveal_.meta_gen;
        return true;
    }
    case UnitKind::GroundStructure: {
        const ObjectHandle h = spawn(player, planet, type, p.object);
        p.structures.push_back(h);
        if (records_.unit_planet_hint.size() <= h.slot())
            records_.unit_planet_hint.resize(static_cast<size_t>(h.slot()) + 1, kInvalidPlanet);
        records_.unit_planet_hint[h.slot()] = planet;
        ++reveal_.meta_gen;
        return true;
    }
    case UnitKind::GroundUnit: {
        // OI galactic (SG 1.7): a company with a Company_Transport_Unit is placed as a transport (surface or a new
        // orbit fleet); without one the former surface placement stays [port].
        if (t.company_transport < rules_->types.size()) return place_company(player, planet, type);
        const ObjectHandle h = spawn(player, planet, type, {});
        p.surface.push_back(h);
        if (records_.unit_planet_hint.size() <= h.slot())
            records_.unit_planet_hint.resize(static_cast<size_t>(h.slot()) + 1, kInvalidPlanet);
        records_.unit_planet_hint[h.slot()] = planet;
        return true;
    }
    case UnitKind::SpaceUnit:
    case UnitKind::Squadron: {
        // 0x401660 [H] (#1022): every created ship is a "fleet of 1" placed by 0x4338d0 in slot 0, a literal: no join, no
        // free-slot search, and slot 0 may be shared with the owner's other fleets there. Story rewards, production and
        // Starting_Forces all come here. Only the local player's zoom consolidates them (FleetManagement merges).
        // [port] GalacticSetup::starting_ships_join: a hand-built setup's starting ships join one fleet (as before #1022).
        const bool join = starting_join_;
        const uint32_t joined = join ? orbit_fleet(player, planet) : kNoFleet;
        const ObjectHandle h = spawn(player, planet, type, {});
        const uint32_t f = join ? joined : create_fleet(player, planet, 0);
        fleets_[f].contents.push_back(h);
        fleets_[f].carried.push_back(0);
        fleet_member_joined(f, h);
        return true;
    }
    default:
        return false;
    }
}

uint32_t GalacticSim::create_fleet(int32_t player, PlanetIndex planet, int32_t slot) {
    SpawnParams sp;
    sp.type = objects::kNone;
    sp.owner = player;
    sp.position = planets_[planet].position;
    FleetState f;
    f.alive = true;
    f.object = store_->create(sp);
    store_->add_behavior(f.object, beh::Fleet);
    store_->add_behavior(f.object, beh::Locomotor);
    f.owner = player;
    f.planet = planet;
    f.position = planets_[planet].position;
    const uint32_t idx = static_cast<uint32_t>(fleets_.size());
    if (fleet_by_slot_.size() <= f.object.slot()) fleet_by_slot_.resize(f.object.slot() + 1, kNoFleet);
    fleet_by_slot_[f.object.slot()] = idx;
    fleets_.push_back(std::move(f));
    live_fleets_.push_back(idx);  // the newest index: still ascending
    planets_[planet].orbit.push_back(idx);
    if (slot >= 0 && slot < kOrbitSlots) fleets_[idx].slot = static_cast<int8_t>(slot);
    else settle_slots(planet);  // the owner's lowest free orbit slot
    return idx;
}

// mcx4 t20 (legacy docs/re/MCX4_T09_RE_ANSWERS.md Q5): the fleet add-member functions 0x430d90 / 0x430f30 set fleet data +0x95
// when the joining unit's type has Prevents_Story_Campaign_Autoresolve; nothing clears it, so the fleet keeps the lock
// after the unit leaves.
void GalacticSim::fleet_member_joined(uint32_t fleet, ObjectHandle unit) {
    if (fleet >= fleets_.size() || !store_->exists(unit)) return;
    ++reveal_.force_gen;
    const size_t slot = unit.slot();
    if (records_.unit_fleet_hint.size() <= slot) records_.unit_fleet_hint.resize(slot + 1, kNoFleet);
    records_.unit_fleet_hint[slot] = fleet;
    if (slot < records_.unit_planet_hint.size()) records_.unit_planet_hint[slot] = kInvalidPlanet;
    const uint32_t t = static_cast<uint32_t>(store_->type(unit));
    if (t < rules_->types.size() && rules_->types[t].prevents_story_autoresolve) fleets_[fleet].story_autoresolve_lock = true;
}

uint32_t GalacticSim::orbit_fleet(int32_t player, PlanetIndex planet) {
    for (uint32_t f : planets_[planet].orbit)
        if (fleets_[f].alive && fleets_[f].owner == player && !fleets_[f].moving) return f;
    return create_fleet(player, planet);
}

void GalacticSim::remove_from_orbit(PlanetIndex planet, uint32_t fleet) {
    if (planet >= planets_.size()) return;
    erase_value(planets_[planet].orbit, fleet);
    fleets_[fleet].slot = -1;
    settle_slots(planet);  // an unslotted fleet may take the slot just freed
}

void GalacticSim::kill_fleet(uint32_t fleet) {
    FleetState& f = fleets_[fleet];
    if (!f.alive) return;
    remove_from_orbit(f.planet, fleet);
    f.alive = false;
    f.moving = false;
    // #2269: release dead fleet buffers (keep path_index <= path.size() for GalacticSim::read validation).
    f.contents.clear();
    f.contents.shrink_to_fit();
    f.carried.clear();
    f.carried.shrink_to_fit();
    f.path.clear();
    f.path.shrink_to_fit();
    f.path_index = 0;
    ++reveal_.force_gen;
    if (const auto it = std::lower_bound(live_fleets_.begin(), live_fleets_.end(), fleet); it != live_fleets_.end() && *it == fleet)
        live_fleets_.erase(it);
    store_->destroy(f.object);
}

PlanetIndex GalacticSim::location_of(ObjectHandle object) const {
    const uint32_t fl = fleet_of(object);
    if (fl != kNoFleet) return fleets_[fl].planet;
    const size_t slot = object.slot();
    if (slot < records_.unit_planet_hint.size()) {
        const PlanetIndex pi = records_.unit_planet_hint[slot];
        if (pi < planets_.size()) {
            const PlanetState& p = planets_[pi];
            if (p.starbase == object ||
                (!p.structures.empty() && std::find(p.structures.begin(), p.structures.end(), object) != p.structures.end()) ||
                (!p.surface.empty() && std::find(p.surface.begin(), p.surface.end(), object) != p.surface.end()))
                return pi;
        }
    }
    if (slot < records_.unit_fleet_hint.size()) {
        const uint32_t hf = records_.unit_fleet_hint[slot];
        if (hf < fleets_.size() && fleets_[hf].alive &&
            std::find(fleets_[hf].contents.begin(), fleets_[hf].contents.end(), object) != fleets_[hf].contents.end())
            return fleets_[hf].planet;
    }
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        const PlanetState& p = planets_[i];
        if (p.starbase == object ||
            (!p.structures.empty() && std::find(p.structures.begin(), p.structures.end(), object) != p.structures.end()) ||
            (!p.surface.empty() && std::find(p.surface.begin(), p.surface.end(), object) != p.surface.end())) {
            if (records_.unit_planet_hint.size() <= slot) records_.unit_planet_hint.resize(slot + 1, kInvalidPlanet);
            records_.unit_planet_hint[slot] = i;
            if (slot < records_.unit_fleet_hint.size()) records_.unit_fleet_hint[slot] = kNoFleet;
            return i;
        }
    }
    for (const uint32_t fi : live_fleets_)
        if (std::find(fleets_[fi].contents.begin(), fleets_[fi].contents.end(), object) != fleets_[fi].contents.end()) {
            if (records_.unit_fleet_hint.size() <= slot) records_.unit_fleet_hint.resize(slot + 1, kNoFleet);
            records_.unit_fleet_hint[slot] = fi;
            if (slot < records_.unit_planet_hint.size()) records_.unit_planet_hint[slot] = kInvalidPlanet;
            return fleets_[fi].planet;
        }
    return kInvalidPlanet;
}

void GalacticSim::emit_production(GalacticEventKind kind, PlanetIndex planet, uint32_t queue, const BuildEntry& e,
                                  int32_t extra) {
    if (!emit_events_) return;
    GalacticEvent ev;
    ev.kind = kind;
    ev.player = e.player;
    ev.planet = planet;
    ev.type = e.type;
    ev.value = static_cast<int32_t>(queue);
    if (kind == GalacticEventKind::ProductionCompleted) ev.object = extra;
    emit(ev);
}

void GalacticSim::emit_cancel(PlanetIndex planet, uint32_t queue, const BuildEntry& e, bool refunded, bool voiced) {
    if (!emit_events_) return;
    GalacticEvent ev;
    ev.kind = GalacticEventKind::ProductionCanceled;
    ev.player = e.player;
    ev.planet = planet;
    ev.type = e.type;
    ev.value = static_cast<int32_t>(queue);
    ev.other_player = refunded ? 1 : 0;
    ev.object = voiced ? kCancelVoiced : 0;
    emit(ev);
}

void GalacticSim::set_company_survivors(ObjectHandle company, std::vector<uint32_t> member_types) {
    if (!store_->exists(company)) return;
    const int32_t id = static_cast<int32_t>(store_->id(company));
    auto it = std::lower_bound(records_.company_survivors.begin(), records_.company_survivors.end(), id,
                               [](const std::pair<int32_t, std::vector<uint32_t>>& e, int32_t v) { return e.first < v; });
    const auto t = static_cast<uint32_t>(store_->type(company));
    bool full = member_types.empty();
    if (!full && t < rules_->types.size()) {
        std::vector<uint32_t> all = rules_->types[t].company_units;
        full = all == member_types;
    }
    if (full) {
        if (it != records_.company_survivors.end() && it->first == id) records_.company_survivors.erase(it);
        return;
    }
    if (it != records_.company_survivors.end() && it->first == id) it->second = std::move(member_types);
    else records_.company_survivors.insert(it, {id, std::move(member_types)});
}

const std::vector<uint32_t>* GalacticSim::company_survivors(ObjectHandle company) const {
    if (records_.company_survivors.empty() || !store_->exists(company)) return nullptr;
    const int32_t id = static_cast<int32_t>(store_->id(company));
    const auto it = std::lower_bound(records_.company_survivors.begin(), records_.company_survivors.end(), id,
                                     [](const std::pair<int32_t, std::vector<uint32_t>>& e, int32_t v) { return e.first < v; });
    return it != records_.company_survivors.end() && it->first == id ? &it->second : nullptr;
}

std::vector<uint32_t> GalacticSim::company_members(ObjectHandle company) const {
    if (const std::vector<uint32_t>* s = company_survivors(company)) return *s;
    if (!store_->exists(company)) return {};
    const auto t = static_cast<uint32_t>(store_->type(company));
    return t < rules_->types.size() ? rules_->types[t].company_units : std::vector<uint32_t>{};
}

void GalacticSim::lose_company_members(ObjectHandle company, std::vector<uint32_t> survivors, PlanetIndex planet) {
    if (!store_->alive(company)) return;
    std::vector<uint32_t> lost = company_members(company);
    for (const uint32_t m : survivors)
        if (const auto it = std::find(lost.begin(), lost.end(), m); it != lost.end()) lost.erase(it);
    if (emit_events_)
        for (const uint32_t m : lost) {
            GalacticEvent ev;
            ev.kind = GalacticEventKind::ObjectDestroyed;
            ev.object = static_cast<int32_t>(store_->id(company));
            ev.type = m;
            ev.player = store_->owner(company);
            ev.planet = planet;
            ev.value = 2;
            emit(ev);
        }
    set_company_survivors(company, std::move(survivors));
}

bool GalacticSim::destroy_object_auto_resolve(ObjectHandle object) {
    destroy_auto_resolve_ = true;
    const bool ok = destroy_object(object);
    destroy_auto_resolve_ = false;
    return ok;
}

bool GalacticSim::destroy_object(ObjectHandle object) {
    if (!store_->alive(object)) return false;
    invalidate_query_memo();
    auto destroyed = [this](ObjectHandle h, PlanetIndex at, bool fleet) {
        if (!fleet && hooks_.scoring.destroyed && store_->alive(h)) hooks_.scoring.destroyed(h);  // storyb t14
        if (!records_.company_survivors.empty() && store_->exists(h)) {  // mcx4 t22
            const int32_t id = static_cast<int32_t>(store_->id(h));
            std::erase_if(records_.company_survivors, [id](const std::pair<int32_t, std::vector<uint32_t>>& e) { return e.first == id; });
        }
        if (!records_.paid_costs.empty() && store_->exists(h)) {  // #191
            const int32_t id = static_cast<int32_t>(store_->id(h));
            std::erase_if(records_.paid_costs, [id](const std::pair<int32_t, float>& e) { return e.first == id; });
        }
        if (!emit_events_ || !store_->alive(h)) return;
        GalacticEvent ev;
        ev.kind = GalacticEventKind::ObjectDestroyed;
        ev.object = static_cast<int32_t>(store_->id(h));
        ev.type = fleet ? kNoIndex : static_cast<uint32_t>(store_->type(h));
        ev.player = store_->owner(h);
        ev.planet = at;
        ev.value = destroy_auto_resolve_ ? 1 : 0;
        emit(ev);
    };
    const uint32_t fl = fleet_of(object);
    if (fl != kNoFleet) {
        for (ObjectHandle m : fleets_[fl].contents) destroyed(m, fleets_[fl].planet, false);
        destroyed(object, fleets_[fl].planet, true);
        for (ObjectHandle m : fleets_[fl].contents) store_->destroy(m);
        kill_fleet(fl);
        return true;
    }
    destroyed(object, emit_events_ ? location_of(object) : kInvalidPlanet, false);
    for (PlanetIndex pi = 0; pi < planets_.size(); ++pi) {
        PlanetState& p = planets_[pi];
        if (p.starbase == object) {
            p.starbase = {};
            p.starbase_level = 0;
            ++reveal_.meta_gen;
            GalacticEvent ev;
            ev.kind = GalacticEventKind::StarbaseLevelChanged;
            ev.player = p.starbase_owner;
            ev.planet = pi;
            ev.value = 0;
            ev.other_player = store_->alive(object) ? static_cast<int32_t>(store_->type(object)) : -1;  // storyb t14
            emit(ev);
            p.starbase_owner = kNoPlayer;
        }
        const size_t before_structures = p.structures.size();
        erase_value(p.structures, object);
        if (p.structures.size() != before_structures) ++reveal_.meta_gen;
        erase_value(p.surface, object);
    }
    for (uint32_t i = 0; i < fleets_.size(); ++i) {
        FleetState& f = fleets_[i];
        if (!f.alive) continue;
        bool removed = false;
        for (size_t k = 0; k < f.contents.size() && !removed; ++k)
            if (f.contents[k] == object) {
                f.contents.erase(f.contents.begin() + static_cast<std::ptrdiff_t>(k));
                f.carried.erase(f.carried.begin() + static_cast<std::ptrdiff_t>(k));
                removed = true;
            }
        if (removed && f.contents.empty()) kill_fleet(i);
    }
    return store_->destroy(object);
}

RejectReason GalacticSim::launch_units(int32_t player, PlanetIndex planet, std::span<const ObjectHandle> units) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet)) return RejectReason::InvalidTarget;
    PlanetState& p = planets_[planet];
    for (ObjectHandle u : units)
        if (std::find(p.surface.begin(), p.surface.end(), u) == p.surface.end() || store_->owner(u) != player)
            return RejectReason::InvalidUnit;
    if (units.empty()) return RejectReason::None;
    const uint32_t f = orbit_fleet(player, planet);
    for (ObjectHandle u : units) {
        erase_value(p.surface, u);
        fleets_[f].contents.push_back(u);
        fleets_[f].carried.push_back(0);
        fleet_member_joined(f, u);
        launch_reveal(planet, u);
    }
    return RejectReason::None;
}

uint32_t GalacticSim::lift_into_new_fleet(int32_t player, PlanetIndex planet, std::span<const ObjectHandle> units) {
    std::vector<ObjectHandle> lifted;
    for (const ObjectHandle u : units) {
        if (!store_->alive(u) || store_->owner(u) != player) continue;
        lifted.push_back(u);
        if (std::erase(planets_[planet].surface, u) > 0) launch_reveal(planet, u);
        const uint32_t from = fleet_containing(u);
        if (from == kNoFleet) continue;
        FleetState& f = fleets_[from];
        const auto at = std::ranges::find(f.contents, u) - f.contents.begin();
        f.contents.erase(f.contents.begin() + at);
        f.carried.erase(f.carried.begin() + at);
        if (f.contents.empty()) kill_fleet(from);
    }
    if (lifted.empty()) return kNoFleet;
    leave_leads(lifted);  // #515
    const uint32_t fleet = create_fleet(player, planet);
    for (const ObjectHandle u : lifted) {
        fleets_[fleet].contents.push_back(u);
        fleets_[fleet].carried.push_back(0);
        fleet_member_joined(fleet, u);
    }
    return fleet;
}

bool GalacticSim::surface_defended(PlanetIndex planet, int32_t player) const {
    const PlanetState& p = planets_[planet];
    return std::any_of(p.structures.begin(), p.structures.end(),
                       [&](ObjectHandle h) { return is_live_ground_structure(h) && hostile(store_->owner(h), player); }) ||
           std::any_of(p.surface.begin(), p.surface.end(),
                       [&](ObjectHandle h) { return store_->alive(h) && hostile(store_->owner(h), player); });
}

bool GalacticSim::invasion_disabled(PlanetIndex planet) const {
    // STY1 (STORY_REWARDS_GALACTIC §1.7 / §3.1): the story's invasion locks refuse the command path; the story's own
    // INVADE_PLANET reward is exempt. DISABLE_DIRECT_INVASION's reader was not found in retail [L]: refused here.
    return !story_.gates.script_invade && (story_.gates.direct_invasion_disabled || story_.gates.has(planet, StoryGates::kNoInvasion));
}

void GalacticSim::emit_units_landed(int32_t player, PlanetIndex planet, size_t count) {
    GalacticEvent ev;
    ev.kind = GalacticEventKind::UnitsLanded;
    ev.player = player;
    ev.planet = planet;
    ev.value = static_cast<int32_t>(count);
    emit(ev);
}

RejectReason GalacticSim::invade(int32_t player, PlanetIndex planet, std::span<const ObjectHandle> units) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet)) return RejectReason::InvalidTarget;
    if (!surface_accessible(planet)) return RejectReason::NotAllowed;  // Invade 0x6ce600 / Land_Units 0x6cec80: 0x375220
    PlanetState& p = planets_[planet];
    const bool defended = surface_defended(planet, player);
    if (defended && !hooks_.conflicts) return RejectReason::NotAllowed;  // needs a battle [L]
    std::vector<ObjectHandle> landing;
    for (uint32_t f : fleets_at(planet, player)) {
        if (fleets_[f].moving) continue;
        for (ObjectHandle m : fleets_[f].contents) {
            if (!store_->alive(m) || rules_->types[store_->type(m)].kind != UnitKind::GroundUnit) continue;
            if (units.empty() || std::find(units.begin(), units.end(), m) != units.end()) landing.push_back(m);
        }
    }
    if (landing.empty()) return RejectReason::InvalidUnit;
    land_invade_presented(player, planet);  // #999: Land_Invade 0x2b0520 announces before the attacker / defender test
    if (defended)  // S10: Land_Invade queues a land conflict (BATTLE_TRANSITIONS §1.3)
        return hooks_.conflicts->on_invade(player, planet, landing) ? RejectReason::None : RejectReason::NotAllowed;
    for (ObjectHandle m : landing) {
        for (uint32_t f : fleets_at(planet, player)) {
            FleetState& fl = fleets_[f];
            for (size_t k = 0; k < fl.contents.size(); ++k)
                if (fl.contents[k] == m) {
                    fl.contents.erase(fl.contents.begin() + static_cast<std::ptrdiff_t>(k));
                    fl.carried.erase(fl.carried.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            if (fl.contents.empty()) kill_fleet(f);
        }
        p.surface.push_back(m);
    }
    ++reveal_.force_gen;
    emit_units_landed(player, planet, landing.size());
    return RejectReason::None;
}

}  // namespace alamo::galactic
