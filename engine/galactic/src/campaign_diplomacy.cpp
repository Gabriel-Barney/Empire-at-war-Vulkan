#include "alamo/galactic/campaign.hpp"
#include "alamo/core/sim_crc.hpp"

#include <algorithm>

namespace alamo::galactic {

// ---- diplomacy: the player relation table (player +0x370; PHASE2_ANSWERS Q5, L1_S4_REMAINING "Relations") -----------

// Defaults [inferred]: different players are enemies unless one of them is an Is_Neutral faction (the former stand-in).
Relation GalacticSim::default_relation(int32_t a, int32_t b) const {
    if (a == b) return Relation::Self;
    if (faction_of(a).is_neutral || faction_of(b).is_neutral) return Relation::Neutral;
    return Relation::Enemy;
}

Relation GalacticSim::relation(int32_t a, int32_t b) const {
    if (!valid_player(a) || !valid_player(b)) return Relation::Neutral;
    if (a == b) return Relation::Self;
    const size_t n = players_.size();
    if (relations_.size() != n * n) return default_relation(a, b);
    return static_cast<Relation>(relations_[static_cast<size_t>(a) * n + static_cast<size_t>(b)]);
}

void GalacticSim::set_relation(int32_t a, int32_t b, Relation r) {
    if (!valid_player(a) || !valid_player(b) || a == b || r == Relation::Self || static_cast<uint8_t>(r) > 3) return;
    const size_t n = players_.size();
    if (relations_.size() != n * n) {  // materialise the defaults on the first change
        relations_.assign(n * n, 0);
        for (size_t i = 0; i < n; ++i)
            for (size_t j = 0; j < n; ++j)
                relations_[i * n + j] = static_cast<uint8_t>(default_relation(static_cast<int32_t>(i), static_cast<int32_t>(j)));
    }
    relations_[static_cast<size_t>(a) * n + static_cast<size_t>(b)] = static_cast<uint8_t>(r);
    relations_[static_cast<size_t>(b) * n + static_cast<size_t>(a)] = static_cast<uint8_t>(r);
    ++reveal_.meta_gen;
}

bool GalacticSim::allied(int32_t a, int32_t b) const {
    const Relation r = relation(a, b);
    return valid_player(a) && valid_player(b) && (r == Relation::Self || r == Relation::Ally);
}

bool GalacticSim::hostile(int32_t a, int32_t b) const { return relation(a, b) == Relation::Enemy; }

bool GalacticSim::diplomacy_state_default() const {
    if (!relations_.empty()) return false;
    for (const PlayerState& p : players_)
        if (!p.unlocked_types.empty()) return false;
    return true;
}

void GalacticSim::hash_diplomacy(StateHasher& h) const {
    h.u32(0x44495031u);  // section marker "DIP1"
    h.u32(static_cast<uint32_t>(relations_.size()));
    for (uint8_t r : relations_) h.u8(r);
    for (const PlayerState& p : players_) {
        h.u32(static_cast<uint32_t>(p.unlocked_types.size()));
        for (uint32_t t : p.unlocked_types) h.u32(t);
    }
}

float GalacticSim::credit_multiplier(int32_t player) const {
    const uint32_t d = players_[static_cast<size_t>(player)].difficulty;
    return d < rules_->difficulties.size() ? rules_->difficulties[d].credit_multiplier : 1.0f;
}

const DifficultyRules* GalacticSim::ai_difficulty(int32_t player) const {
    if (!valid_player(player)) return nullptr;
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    return ps.ai && !ps.human && ps.difficulty < rules_->difficulties.size() ? &rules_->difficulties[ps.difficulty] : nullptr;
}

bool GalacticSim::set_ai_difficulty(int32_t player, uint32_t difficulty) {
    if (!valid_player(player)) return false;
    PlayerState& ps = players_[static_cast<size_t>(player)];
    if (!ps.ai || ps.human || ps.difficulty == difficulty) return false;
    ps.difficulty = difficulty;
    return true;
}

int32_t GalacticSim::player_of_faction(std::string_view faction) const {
    return player_of_faction(rules_->find_faction(faction));
}
int32_t GalacticSim::player_of_faction(uint32_t faction) const {
    for (size_t i = 0; i < players_.size(); ++i)
        if (players_[i].faction == faction) return static_cast<int32_t>(i);
    return kNoPlayer;
}

uint32_t GalacticSim::fleet_of(ObjectHandle object) const {
    if (!store_->exists(object) || object.slot() >= fleet_by_slot_.size()) return kNoFleet;
    const uint32_t f = fleet_by_slot_[object.slot()];
    return (f < fleets_.size() && fleets_[f].alive && fleets_[f].object == object) ? f : kNoFleet;
}

PlanetIndex GalacticSim::planet_of(ObjectHandle object) const {
    if (!store_->exists(object) || object.slot() >= planet_by_slot_.size()) return kInvalidPlanet;
    const PlanetIndex p = planet_by_slot_[object.slot()];
    return (p < planets_.size() && planets_[p].object == object) ? p : kInvalidPlanet;
}

std::vector<uint32_t> GalacticSim::fleets_at(PlanetIndex planet, int32_t player) const {
    std::vector<uint32_t> out;
    if (planet >= planets_.size()) return out;
    for (uint32_t f : planets_[planet].orbit)
        if (fleets_[f].alive && fleets_[f].owner == player) out.push_back(f);
    return out;
}

int32_t GalacticSim::structure_family_count(PlanetIndex planet, bool orbital) const {
    if (!valid_planet(planet)) return 0;
    const PlanetState& p = planets_[planet];
    int32_t n = orbital ? 0 : ground_structure_count(planet);
    if (orbital && p.starbase_level > 0)
        for (ObjectHandle s : p.structures)
            if (store_->alive(s) && is_orbital_structure_type(rules_->types[static_cast<size_t>(store_->type(s))])) ++n;
    for (const auto& q : p.queue)
        for (const BuildEntry& e : q)
            n += (orbital ? is_orbital_structure_type(rules_->types[e.type]) : is_ground_structure_type(rules_->types[e.type])) ? 1 : 0;
    return n;
}

bool GalacticSim::is_live_ground_structure(ObjectHandle h) const {
    return store_->alive(h) && is_ground_structure_type(rules_->types[static_cast<size_t>(store_->type(h))]);
}

int32_t GalacticSim::ground_structure_count(PlanetIndex planet) const {
    const std::vector<ObjectHandle>& s = planets_[planet].structures;
    return static_cast<int32_t>(std::count_if(s.begin(), s.end(), [this](ObjectHandle h) { return is_live_ground_structure(h); }));
}

int32_t GalacticSim::ground_base_level(PlanetIndex planet) const {
    // Ground base level (planet data +0x130) is not kept as its own counter: it is the recount 0x4bdaa0 (A2M_R2_RE_A §1.1-1.2
    // [H], a2m r2), the number of live, finished ground structures (DUMMY_GROUND_STRUCTURE 0x5F, is_ground_structure_type)
    // in the planet's ground-structure list, each counting 1, clamped to 5. Queued structures and orbital structures never
    // count. The original recounts on every add / remove; counting on read gives the same value.
    const auto level = [&] { return std::min(ground_structure_count(planet), 5); };
    if (!query_memo_) return level();
    auto& cache = query_memo_->ground_base_levels;
    if (cache.size() != planets_.size()) cache.assign(planets_.size(), int8_t{-1});
    if (cache[planet] < 0) cache[planet] = static_cast<int8_t>(level());
    return cache[planet];
}

int32_t GalacticSim::planets_owned(int32_t player) const {
    int32_t n = 0;
    for (const PlanetState& p : planets_)
        if (p.is_planet && p.owner == player) ++n;
    return n;
}

bool GalacticSim::pays_as_you_go(int32_t player) const {
    // 0x289050 [H]: every non-human player pays as it goes; humans follow Pay_As_You_Go.
    const PlayerState& p = players_[static_cast<size_t>(player)];
    return !p.human || rules_->constants.pay_as_you_go;
}

uint32_t GalacticSim::route_between(PlanetIndex a, PlanetIndex b) const {
    if (a >= graph_.size()) return kNoRoute;
    for (uint32_t e = graph_.edge_begin(a); e < graph_.edge_end(a); ++e)
        if (graph_.neighbour(e) == b) return graph_.route(e);
    return kNoRoute;
}

PlayerView GalacticSim::player_view(int32_t player, bool for_path) const {
    const QueryScan scan(*this);  // every planet's visibility mask: one auto-spy holder scan
    PlayerView v;
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    v.is_human = ps.human;
    v.has_ai_system = ps.ai;
    v.benefits_from_corruption = benefits(player);
    const size_t n = planets_.size();
    v.corrupted.resize(n);
    v.unowned_or_neutral.resize(n);
    v.held_by_ally.resize(n);
    v.hidden.resize(n);
    // AI branch of Is_Planet_Passable_For_Player (0x3f2510): for a mover with an AI system, flag 1 vs flag 0 follows the
    // PERCEIVED owner (Variable_Target.TargetPlayerID resolved to a player whose faction is not Is_Neutral, GALACTIC_ECONOMY
    // 6.4). The sim keeps no fogged memory, so the stand-in is the TRUE owner [port]: a player, not neutral (the same bit
    // as unowned_or_neutral, inverted) [M]. The AI's own view (engine/ai GalacticPerception::fill_view) overlays the
    // remembered owner and ai_eval_failed. Evaluation never fails here (ai_eval_failed stays empty = none) [port].
    if (v.has_ai_system) v.ai_perceived_non_neutral.resize(n);
    // GRC 1.1: the LOCAL player's raw revealed bytes (hop gate) and the mode's auto-reveal (Is_Planet_Revealed).
    v.fog_disabled = reveal_.auto_reveal;
    v.revealed.resize(n);
    for (size_t i = 0; i < n; ++i) v.revealed.set(i, planets_[i].revealed);
    for (size_t i = 0; i < n; ++i) {
        const PlanetState& p = planets_[i];
        if (!p.is_planet) {
            v.hidden.set(i);
            continue;
        }
        v.corrupted.set(i, p.corruption != kCorruptionNone);
        v.unowned_or_neutral.set(i, !valid_player(p.owner) || faction_of(p.owner).is_neutral);
        if (v.has_ai_system) v.ai_perceived_non_neutral.set(i, valid_player(p.owner) && !faction_of(p.owner).is_neutral);
        v.held_by_ally.set(i, allied(player, p.owner) && p.control > 0.0f);  // 0x4ad9f0: relation 0 (self / ally)
        v.hidden.set(i, is_planet_hidden(static_cast<PlanetIndex>(i)));
    }
    // GRC 2: the LOCAL player's visibility mask (+0x1a8, the original reads the local mask whatever the mover: quirk kept)
    // bits 0x1 Planet_Ownership and 0x10 Fleet_Presence. No local player: left empty (= all visible).
    if (valid_player(reveal_.local_player) && !(for_path && v.has_ai_system && !v.is_human)) {
        v.ownership_visible.resize(n);
        v.local_orbit_visible.resize(n);
        std::vector<uint32_t> masks;
        all_visibility_masks(reveal_.local_player, masks);
        for (size_t i = 0; i < n; ++i) {
            if (!planets_[i].is_planet) continue;
            const uint32_t m = masks[i];
            v.ownership_visible.set(i, (m & kVisPlanetOwnership) != 0);
            v.local_orbit_visible.set(i, (m & kVisFleetPresence) != 0);
        }
    }
    // Is_Planet_Dangerous (0x3f18c0) for a mover without AI perception: a base not held by the mover or an ally; else, where the
    // local player sees the orbit, any fleet of someone else (a hidden one too). An AI's danger is perceived: engine/ai fills it.
    // [port] retail asks the perception too for a human whom the campaign gives an AI type.
    if (v.is_human || !v.has_ai_system) {
        v.dangerous.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const PlanetState& p = planets_[i];
            if (!p.is_planet) continue;
            v.dangerous.set(i, p.starbase_level != 0
                                   ? !v.held_by_ally.test(i)
                                   : PlayerView::bit(v.local_orbit_visible, static_cast<PlanetIndex>(i), true) &&
                                         std::ranges::any_of(p.orbit, [&](uint32_t f) {
                                             return fleets_[f].alive && !allied(player, fleets_[f].owner);
                                         }));
        }
    }
    // S10: planets in the conflict list (only set while conflicts are attached; empty => none).
    for (size_t i = 0; i < n; ++i)
        if (planets_[i].in_battle) {
            if (v.in_battle.empty()) v.in_battle.resize(n);
            v.in_battle.set(i);
        }
    return v;
}

}  // namespace alamo::galactic
