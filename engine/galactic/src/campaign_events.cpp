#include "alamo/galactic/campaign.hpp"

#include <algorithm>
#include <span>
#include <utility>

namespace alamo::galactic {

// ---- story / ability hooks ------------------------------------------------------------------------------------

void GalacticSim::set_corruption(PlanetIndex planet, int8_t type, int32_t corrupting_player) {
    if (!valid_planet(planet)) return;
    const int8_t old = planets_[planet].corruption;
    const int32_t old_player = planets_[planet].corrupting_player;
    cancel_corruption_transition(planet);  // GRC 4.3 planet reset / instant paths
    planets_[planet].corruption = type;
    planets_[planet].corrupting_player = type == kCorruptionNone ? kNoPlayer : corrupting_player;
    rebuild_corruption_pairs(planet);
    if (old != type) {
        ++reveal_.meta_gen;
        corruption_unlocks(planet, old, old_player);
    }
    if (old != type) {
        GalacticEvent ev;
        ev.kind = GalacticEventKind::CorruptionChanged;
        ev.planet = planet;
        ev.player = planets_[planet].corrupting_player;
        ev.value = type;
        ev.other_player = old;
        emit(ev);
    }
}
float GalacticSim::tactical_corruption_multiplier(PlanetIndex planet, int32_t player, TacticalCorruption kind) const {
    if (!valid_planet(planet) || !valid_player(player)) return 1.0f;
    const uint32_t f = players_[static_cast<size_t>(player)].faction;
    if (f >= rules_->factions.size()) return 1.0f;
    const FactionRules& fr = rules_->factions[f];
    const bool corrupted = planets_[planet].corruption != kCorruptionNone;  // 0x3a0910
    const auto entry = [](const std::vector<float>& v, size_t i) { return i < v.size() ? v[i] : 1.0f; };
    switch (kind) {
        case TacticalCorruption::PadPrice: return corrupted ? entry(fr.corruption_tactical_pad_price_mult, 1) : 1.0f;
        case TacticalCorruption::ProductionPrice: return entry(fr.corruption_tactical_production_price_mult, corrupted ? 1u : 0u);
        case TacticalCorruption::ProductionTime: return entry(fr.corruption_tactical_production_time_mult, corrupted ? 1u : 0u);
    }
    return 1.0f;
}

int32_t GalacticSim::orbit_controller(PlanetIndex planet) const {
    if (!valid_planet(planet)) return kNoPlayer;
    const PlanetState& p = planets_[planet];
    if (p.starbase_level > 0) return p.starbase_owner;
    int32_t first_hidden = kNoPlayer;
    for (uint32_t f : p.orbit) {
        if (f >= fleets_.size() || !fleets_[f].alive) continue;
        if (!hidden(fleets_[f].object)) return fleets_[f].owner;
        if (first_hidden == kNoPlayer) first_hidden = fleets_[f].owner;
    }
    return first_hidden;
}

int32_t GalacticSim::route_toll(int32_t player, uint32_t fleet, std::span<const PlanetIndex> path,
                                std::vector<std::pair<int32_t, int32_t>>* payees) const {
    if (!valid_player(player) || fleet >= fleets_.size() || !fleets_[fleet].alive || path.size() < 3) return 0;
    const PlayerState& mover = players_[static_cast<size_t>(player)];
    if (mover.faction >= rules_->factions.size() || !rules_->factions[mover.faction].benefits_from_corruption) return 0;
    const DifficultyRules* ai = ai_difficulty(player);  // an AI player's adjustment (none: the all-1.0 one, no scaling)
    int32_t total = 0;
    for (size_t i = 1; i + 1 < path.size(); ++i) {
        const PlanetIndex pl = path[i];
        if (!valid_planet(pl) || orbit_controller(pl) == player) continue;
        const int32_t owner = planets_[pl].owner;
        const bool cheap = valid_player(owner) && players_[static_cast<size_t>(owner)].faction < rules_->factions.size() &&
                           rules_->factions[players_[static_cast<size_t>(owner)].faction].easily_bribed;
        int32_t sum = 0;
        for (ObjectHandle m : fleets_[fleet].contents) {  // [port] fleet members: transports are single objects here
            if (!store_->alive(m)) continue;
            const uint32_t t = static_cast<uint32_t>(store_->type(m));
            if (t < rules_->types.size()) sum += cheap ? rules_->types[t].cheap_bribe_cost : rules_->types[t].expensive_bribe_cost;
        }
        if (ai) sum = static_cast<int32_t>(static_cast<float>(sum) * ai->bribe_cost_multiplier);
        total += sum;
        if (payees) payees->emplace_back(owner, sum);
    }
    return total;
}

bool GalacticSim::autoresolve_excluded(PlanetIndex planet, bool land) const {
    if (!story_.story_campaign || !valid_planet(planet)) return false;  // 0x3ca480 / 0x30d710 / 0x30e2f0 test only story campaigns
    const uint32_t t = planets_[planet].type;
    return std::any_of(story_.autoresolve_exclusions.begin(), story_.autoresolve_exclusions.end(),
                       [t, land](const std::pair<uint32_t, bool>& e) { return e.first == t && e.second == land; });
}
void GalacticSim::autoresolve_exclusion_won(PlanetIndex planet, bool land) {
    if (!valid_planet(planet)) return;
    const uint32_t t = planets_[planet].type;
    const auto it = std::find_if(story_.autoresolve_exclusions.begin(), story_.autoresolve_exclusions.end(),
                                 [t, land](const std::pair<uint32_t, bool>& e) { return e.first == t && e.second == land; });
    if (it != story_.autoresolve_exclusions.end()) story_.autoresolve_exclusions.erase(it);
}
void GalacticSim::set_black_market_influence(PlanetIndex planet, bool on) {
    if (valid_planet(planet)) {
        planets_[planet].black_market_influences = on;
        ++reveal_.meta_gen;
    }
}
void GalacticSim::set_destroyed(PlanetIndex planet, bool destroyed) {
    if (valid_planet(planet)) {
        planets_[planet].destroyed = destroyed;
        ++reveal_.meta_gen;
    }
}
void GalacticSim::set_credit_halt(PlanetIndex planet, int32_t until_frame) {
    if (valid_planet(planet)) {
        planets_[planet].halt_until = std::max(planets_[planet].halt_until, until_frame);
        ++reveal_.meta_gen;
    }
}
void GalacticSim::set_siphon(PlanetIndex planet, int32_t player, float fraction, int32_t until_frame) {
    if (!valid_planet(planet)) return;
    PlanetState& p = planets_[planet];
    p.clear_siphon();  // the hero type and object: set by Siphon_Credits_Ability after this call (galab)
    p.siphon_player = player;
    p.siphon_fraction = fraction;
    p.siphon_until = until_frame;
    ++reveal_.meta_gen;
}
void GalacticSim::set_income_limits(PlanetIndex planet, bool has_min, float min_value, bool has_max, float max_value) {
    if (!valid_planet(planet)) return;
    PlanetState& p = planets_[planet];
    p.min_income_set = has_min;
    p.min_income = min_value;
    p.max_income_set = has_max;
    p.max_income = max_value;
    ++reveal_.meta_gen;
}
void GalacticSim::add_income_entry(PlanetIndex planet, float value, int32_t expiry) {
    if (!valid_planet(planet)) return;
    IncomeEntry e;
    e.kind = kIncomeAbility;
    e.value = value;
    e.expiry = expiry;
    planets_[planet].income.push_back(e);
    ++reveal_.meta_gen;
}
void GalacticSim::set_hidden(PlanetIndex planet, bool hidden) {
    if (valid_planet(planet)) {
        planets_[planet].hidden = hidden;
        ++reveal_.meta_gen;
    }
}
void GalacticSim::set_tech_level(int32_t player, int32_t level, bool sweep) {
    if (!valid_player(player)) return;
    PlayerState& ps = players_[static_cast<size_t>(player)];
    const int32_t old = ps.tech_level;
    ps.tech_level = std::min(level < 1 ? 0 : level, ps.max_tech_level);
    if (old != ps.tech_level) {
        ++reveal_.meta_gen;
        GalacticEvent ev;
        ev.kind = GalacticEventKind::TechLevelChanged;
        ev.player = player;
        ev.value = ps.tech_level;
        ev.other_player = old;
        emit(ev);
    }
    if (!sweep) return;
    for (uint32_t type = 0; type < rules_->types.size(); ++type) {  // type-manager order
        const TypeInfo& t = rules_->types[type];
        if (t.build_initially_locked && t.sliceable && t.tech_level < ps.tech_level && !type_unlocked(player, type) &&
            type_affiliated(type, player))
            unlock_type(player, type, 1);
    }
}

bool GalacticSim::raise_tech_level(int32_t player) {
    if (!valid_player(player)) return false;
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (ps.tech_level >= ps.max_tech_level) return false;
    set_tech_level(player, ps.tech_level + 1, true);
    return true;
}

// ---- S10 battle write-back hooks --------------------------------------------------------------------------------

void GalacticSim::set_in_battle(PlanetIndex planet, bool on) {
    if (valid_planet(planet)) planets_[planet].in_battle = on;
}

const GalacticSim::StructureSlot* GalacticSim::structure_slot(objects::ObjectId object) const {
    const auto it = std::lower_bound(records_.structure_slots.begin(), records_.structure_slots.end(), object,
                                     [](const StructureSlot& e, objects::ObjectId v) { return e.object < v; });
    return it != records_.structure_slots.end() && it->object == object ? &*it : nullptr;
}

void GalacticSim::set_structure_slot(objects::ObjectId object, int32_t slot, int32_t marker) {
    if (object == objects::kNoObjectId) return;
    const auto it = std::lower_bound(records_.structure_slots.begin(), records_.structure_slots.end(), object,
                                     [](const StructureSlot& e, objects::ObjectId v) { return e.object < v; });
    if (it != records_.structure_slots.end() && it->object == object) {
        it->slot = slot;
        it->marker = marker;
        return;
    }
    records_.structure_slots.insert(it, StructureSlot{object, slot, marker});
}

void GalacticSim::set_object_marker(objects::ObjectId object, int32_t marker) {
    if (object == objects::kNoObjectId) return;
    const auto it = std::lower_bound(records_.structure_slots.begin(), records_.structure_slots.end(), object,
                                     [](const StructureSlot& e, objects::ObjectId v) { return e.object < v; });
    const bool found = it != records_.structure_slots.end() && it->object == object;
    if (found && it->slot < 0 && marker < 0) {
        records_.structure_slots.erase(it);
    } else if (found) {
        it->marker = marker;
    } else if (marker >= 0) {
        records_.structure_slots.insert(it, StructureSlot{object, -1, marker});
    }
}

bool GalacticSim::pathfinder(ObjectHandle unit) const {
    if (records_.pathfinders.empty() || !store_->alive(unit)) return false;
    return std::binary_search(records_.pathfinders.begin(), records_.pathfinders.end(), static_cast<int32_t>(store_->id(unit)));
}

void GalacticSim::set_pathfinder(objects::ObjectId object, bool on) {
    const auto id = static_cast<int32_t>(object);
    const auto it = std::lower_bound(records_.pathfinders.begin(), records_.pathfinders.end(), id);
    const bool found = it != records_.pathfinders.end() && *it == id;
    if (on && !found) records_.pathfinders.insert(it, id);
    else if (!on && found) records_.pathfinders.erase(it);
}

RejectReason GalacticSim::set_gui_index(int32_t player, ObjectHandle unit, uint32_t index) {
    if (!store_->alive(unit)) return RejectReason::InvalidUnit;
    if (store_->owner(unit) != player) return RejectReason::NotOwner;  // [port] retail's execute checks no owner
    std::erase_if(records_.pathfinders, [this](int32_t id) { return !store_->alive(store_->find(static_cast<objects::ObjectId>(id))); });
    set_pathfinder(store_->id(unit), index == commands::kPathfinderGuiIndex);
    return RejectReason::None;
}

void GalacticSim::keep_one_lead(uint32_t fleet, const std::vector<ObjectHandle>& moved) {
    if (records_.pathfinders.empty() || fleet >= fleets_.size()) return;
    bool has = false;
    for (const ObjectHandle m : fleets_[fleet].contents) has = has || pathfinder(m);
    if (has) leave_leads(moved);
}

void GalacticSim::leave_leads(const std::vector<ObjectHandle>& moved) {
    if (records_.pathfinders.empty()) return;
    for (const ObjectHandle m : moved)
        if (store_->alive(m)) set_pathfinder(store_->id(m), false);
}

void GalacticSim::keep_built_objects(PlanetIndex planet, int32_t keep) {
    // AI_GALACTIC_TOKENS §9.4 owner filter 0x4b7d90: last to first, every record owned by another player is erased.
    if (planet >= planets_.size()) return;
    std::vector<PersistedBuiltObject>& v = planets_[planet].built_objects;
    for (size_t i = v.size(); i-- > 0;)
        if (v[i].owner != keep) v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
}

bool GalacticSim::add_upgrade_object(PlanetIndex planet, int32_t owner, uint32_t type) {
    if (!valid_planet(planet) || type >= rules_->types.size()) return false;
    std::vector<PersistedUpgradeObject>& v = planets_[planet].upgrade_objects;
    for (const PersistedUpgradeObject& r : v)
        if (r.owner == owner && r.type == type) return false;
    v.push_back(PersistedUpgradeObject{type, owner, frame_});
    return true;
}

bool GalacticSim::remove_upgrade_object(PlanetIndex planet, int32_t owner, uint32_t type) {
    if (!valid_planet(planet)) return false;
    std::vector<PersistedUpgradeObject>& v = planets_[planet].upgrade_objects;
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].owner == owner && v[i].type == type) {
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    return false;
}

bool GalacticSim::replace_starbase(PlanetIndex planet, uint32_t type) {
    if (!valid_planet(planet)) return false;
    PlanetState& p = planets_[planet];
    if (!store_->alive(p.starbase)) return false;
    if (type == kNoIndex || type >= rules_->types.size()) return destroy_object(p.starbase);
    const int32_t owner = p.starbase_owner;
    const int32_t old_type = static_cast<int32_t>(store_->type(p.starbase));  // storyb t14
    set_paid_cost(p.starbase, 0.0f);  // #191: the replaced base's record goes with it
    store_->destroy(p.starbase);
    p.starbase = spawn(owner, planet, type, p.object);
    p.starbase_level = rules_->types[type].base_level;
    ++reveal_.meta_gen;
    GalacticEvent ev;
    ev.kind = GalacticEventKind::StarbaseLevelChanged;
    ev.player = owner;
    ev.planet = planet;
    ev.type = type;
    ev.value = p.starbase_level;
    ev.other_player = old_type;
    emit(ev);
    return true;
}

// refix t05 (A2GAL_READINGS 2.2, starbase_type()): the planet's starbase type is its starbase object's type.
uint32_t GalacticSim::starbase_type(PlanetIndex planet) const {
    if (!valid_planet(planet) || !store_->alive(planets_[planet].starbase)) return kNoIndex;
    const auto t = static_cast<uint32_t>(store_->type(planets_[planet].starbase));
    return t < rules_->types.size() ? t : kNoIndex;
}

// refix t05 [port]: a starbase object that left the store without destroy_object (no sim bookkeeping) is a destroyed
// starbase: level 0, owner none, StarbaseLevelChanged as destroy_object emits it. Planet row order; nothing happens
// while every planet's starbase state is consistent (the normal case), so no hashed state changes then.
void GalacticSim::sync_starbases() {
    for (PlanetIndex pi = 0; pi < planets_.size(); ++pi) {
        PlanetState& p = planets_[pi];
        if (store_->alive(p.starbase) || (!p.starbase && p.starbase_level == 0 && p.starbase_owner == kNoPlayer)) continue;
        const bool had_level = p.starbase_level != 0;
        p.starbase = {};
        p.starbase_level = 0;
        ++reveal_.meta_gen;
        if (had_level) {
            GalacticEvent ev;
            ev.kind = GalacticEventKind::StarbaseLevelChanged;
            ev.player = p.starbase_owner;
            ev.planet = pi;
            ev.value = 0;
            emit(ev);
        }
        p.starbase_owner = kNoPlayer;
    }
}

void GalacticSim::clear_queue(PlanetIndex planet, uint32_t queue) {
    if (!valid_planet(planet) || queue > 1) return;
    auto& qv = planets_[planet].queue[queue];
    if (qv.empty()) return;
    while (!qv.empty()) {
        emit_cancel(planet, queue, qv.back(), false, false);  // battle-end wipe: silent
        qv.pop_back();
    }
    ++reveal_.meta_gen;
    invalidate_query_memo();
}

// ---- S4 event stream ------------------------------------------------------------------------------------------

void GalacticSim::drain_events(std::vector<GalacticEvent>& out) {
    out.insert(out.end(), events_.begin(), events_.end());
    events_.clear();
}

std::string_view galactic_event_name(GalacticEventKind kind) {
    switch (kind) {
    case GalacticEventKind::PlanetOwnerChanged: return "PlanetOwnerChanged";
    case GalacticEventKind::FleetDeparted: return "FleetDeparted";
    case GalacticEventKind::FleetArrived: return "FleetArrived";
    case GalacticEventKind::FleetBounced: return "FleetBounced";
    case GalacticEventKind::ProductionBegin: return "ProductionBegin";
    case GalacticEventKind::ProductionCanceled: return "ProductionCanceled";
    case GalacticEventKind::ProductionCompleted: return "ProductionCompleted";
    case GalacticEventKind::StarbaseLevelChanged: return "StarbaseLevelChanged";
    case GalacticEventKind::ObjectDestroyed: return "ObjectDestroyed";
    case GalacticEventKind::UnitsLanded: return "UnitsLanded";
    case GalacticEventKind::CorruptionChanged: return "CorruptionChanged";
    case GalacticEventKind::TechLevelChanged: return "TechLevelChanged";
    case GalacticEventKind::GalacticDayPassed: return "GalacticDayPassed";
    case GalacticEventKind::BattleWon: return "BattleWon";
    case GalacticEventKind::BattleLost: return "BattleLost";
    case GalacticEventKind::BattleRetreat: return "BattleRetreat";
    // P4 sim
    case GalacticEventKind::SpecialDialog: return "SpecialDialog";
    case GalacticEventKind::SpecialError: return "SpecialError";
    case GalacticEventKind::SpecialApplied: return "SpecialApplied";
    case GalacticEventKind::BlackMarketPurchase: return "BlackMarketPurchase";
    case GalacticEventKind::GalacticSabotage: return "GalacticSabotage";
    case GalacticEventKind::SabotageVigilance: return "SabotageVigilance";
    case GalacticEventKind::PlanetDestroyed: return "PlanetDestroyed";
    case GalacticEventKind::SuperWeaponHacked: return "SuperWeaponHacked";
    case GalacticEventKind::HeroRespawnScheduled: return "HeroRespawnScheduled";
    case GalacticEventKind::HeroRespawned: return "HeroRespawned";
    case GalacticEventKind::TypeUnlocked: return "TypeUnlocked";
    case GalacticEventKind::Slice: return "Slice";
    case GalacticEventKind::CorruptionStarted: return "CorruptionStarted";
    case GalacticEventKind::SiphonStarted: return "SiphonStarted";
    case GalacticEventKind::SiphonVigilance: return "SiphonVigilance";
    case GalacticEventKind::HeroNeutralized: return "HeroNeutralized";
    case GalacticEventKind::NeutralizeDialog: return "NeutralizeDialog";
    case GalacticEventKind::NeutralizeVigilance: return "NeutralizeVigilance";
    case GalacticEventKind::SpecialPresented: return "SpecialPresented";
    case GalacticEventKind::LandInvade: return "LandInvade";
    case GalacticEventKind::Count: break;
    }
    return "?";
}

}  // namespace alamo::galactic
