#include <algorithm>

#include "alamo/core/frames.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/galactic/campaign.hpp"

namespace alamo::galactic {

// ---- hack (P4 3) ------------------------------------------------------------------------------------------------------

ObjectHandle GalacticSim::hack_find_super_weapon(PlanetIndex planet) const {
    const uint32_t req = special().hack_required_type;
    if (!valid_planet(planet) || req == kNoIndex) return {};
    for (uint32_t f : planets_[planet].orbit) {  // fleets of X in list order, members in order, any owner [H]
        if (!fleets_[f].alive) continue;
        for (ObjectHandle m : fleets_[f].contents)
            if (store_->alive(m) && static_cast<uint32_t>(store_->type(m)) == req) return m;
    }
    return {};
}

void GalacticSim::lock_type(int32_t player, uint32_t type, bool locked) {
    if (!valid_player(player)) return;
    std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].locked_types;
    const auto it = std::find(v.begin(), v.end(), type);
    if (locked && it == v.end()) {
        v.push_back(type);  // 0x27f7c0
        ++reveal_.meta_gen;
    }
    if (!locked && it != v.end()) {
        v.erase(it);  // 0x286100
        ++reveal_.meta_gen;
    }
}

bool GalacticSim::type_locked(int32_t player, uint32_t type) const {
    if (!valid_player(player)) return false;
    const std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].locked_types;
    return std::find(v.begin(), v.end(), type) != v.end();
}

void GalacticSim::unlock_type(int32_t player, uint32_t type, int32_t source) {
    if (!valid_player(player) || type >= rules_->types.size()) return;
    std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].unlocked_types;
    if (std::find(v.begin(), v.end(), type) != v.end()) return;  // 0x27f860: no duplicates
    v.push_back(type);
    ++reveal_.meta_gen;
    GalacticEvent ev;
    ev.kind = GalacticEventKind::TypeUnlocked;
    ev.player = player;
    ev.type = type;
    ev.value = source;
    emit(ev);
}

bool GalacticSim::type_unlocked(int32_t player, uint32_t type) const {
    if (!valid_player(player)) return false;
    const std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].unlocked_types;
    return std::find(v.begin(), v.end(), type) != v.end();
}

void GalacticSim::remove_unlock(int32_t player, uint32_t type) {
    if (!valid_player(player)) return;
    std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].unlocked_types;
    const auto it = std::find(v.begin(), v.end(), type);
    if (it != v.end()) {
        v.erase(it);
        ++reveal_.meta_gen;
    }
}

void GalacticSim::unlock_tech(int32_t player, uint32_t type) {
    if (!valid_player(player) || type >= rules_->types.size()) return;
    lock_type(player, type, false);
    unlock_type(player, type, 3);
}

bool GalacticSim::type_affiliated(uint32_t type, int32_t player) const {
    if (!valid_player(player) || type >= rules_->types.size()) return false;
    const TypeInfo& t = rules_->types[type];
    if (!t.data_rules && t.affiliation.empty()) return true;  // hand-built rules: empty = any faction [port]
    const uint32_t f = players_[static_cast<size_t>(player)].faction;
    return std::find(t.affiliation.begin(), t.affiliation.end(), f) != t.affiliation.end();
}

std::vector<uint32_t> GalacticSim::slice_candidates(int32_t player) const {
    std::vector<uint32_t> out;
    if (!valid_player(player)) return out;
    const int32_t tech = players_[static_cast<size_t>(player)].tech_level;
    for (uint32_t type = 0; type < rules_->types.size(); ++type) {
        const TypeInfo& t = rules_->types[type];
        if (t.build_initially_locked && t.sliceable && t.tech_level <= tech && !type_unlocked(player, type) &&
            !type_locked(player, type) && type_affiliated(type, player))
            out.push_back(type);
    }
    return out;
}

void GalacticSim::buildable_unit_reward(int32_t player, uint32_t unlock, uint32_t obsolete) {
    if (!valid_player(player)) return;
    if (unlock < rules_->types.size()) unlock_tech(player, unlock);
    if (obsolete < rules_->types.size()) lock_type(player, obsolete, true);
    const uint32_t f = players_[static_cast<size_t>(player)].faction;
    if (f < rules_->factions.size() && iequals(rules_->factions[f].name, rules_->constants.good_side_name) &&
        slice_candidates(player).empty())
        raise_tech_level(player);
}

uint32_t GalacticSim::corruption_unlock(PlanetIndex planet, int8_t type) const {
    if (!valid_planet(planet) || type == kCorruptionNone) return kNoIndex;
    const uint32_t pt = planets_[planet].type;
    if (pt >= special().types.size()) return kNoIndex;
    for (const CorruptionChoiceDef& c : special().types[pt].corruption)
        if (c.type == type) return c.success_unlock < rules_->types.size() ? c.success_unlock : kNoIndex;
    return kNoIndex;
}

float GalacticSim::corruption_credit_bonus(PlanetIndex planet, int8_t type) const {
    if (!valid_planet(planet) || type == kCorruptionNone) return 0.0f;
    const uint32_t pt = planets_[planet].type;
    if (pt >= special().types.size()) return 0.0f;
    for (const CorruptionChoiceDef& c : special().types[pt].corruption)
        if (c.type == type) return c.success_credit_bonus;  // slot 1, 2, 3: the first match (a repeated type pays slot 1)
    return 0.0f;
}

void GalacticSim::pay_corruption_bonus(PlanetIndex planet, int8_t type, int32_t player) {
    if (!valid_player(player)) return;
    const float bonus = corruption_credit_bonus(planet, type);
    if (bonus > 0.0f) add_credits(player, bonus, false);
}

uint32_t GalacticSim::corruption_tactical_upgrade(PlanetIndex planet, int8_t type) const {
    if (!valid_planet(planet) || type == kCorruptionNone) return kNoIndex;
    const uint32_t pt = planets_[planet].type;
    if (pt >= special().types.size()) return kNoIndex;
    for (const CorruptionChoiceDef& c : special().types[pt].corruption)  // slot 1, 2, 3: the first match
        if (c.type == type) return c.success_tactical_upgrade < rules_->types.size() ? c.success_tactical_upgrade : kNoIndex;
    return kNoIndex;
}

void GalacticSim::corruption_upgrades(PlanetIndex planet, int8_t new_type, int8_t old_type, int32_t player) {
    if (!valid_planet(planet)) return;
    const auto add = [planet](PlayerState& ps, uint32_t t) {  // 0x27f9a0: no repeated pair
        const std::pair<PlanetIndex, uint32_t> e{planet, t};
        if (std::find(ps.planet_upgrades.begin(), ps.planet_upgrades.end(), e) == ps.planet_upgrades.end())
            ps.planet_upgrades.push_back(e);
    };
    const auto remove = [planet](PlayerState& ps, uint32_t t) {  // 0x2861f0: the first match
        const auto it = std::find(ps.planet_upgrades.begin(), ps.planet_upgrades.end(), std::pair<PlanetIndex, uint32_t>{planet, t});
        if (it != ps.planet_upgrades.end()) ps.planet_upgrades.erase(it);
    };
    const auto faction_upgrade = [this](const PlayerState& ps, int8_t type) -> uint32_t {  // 0x33e310: types 0..7
        if (ps.faction >= rules_->factions.size() || type < 0 || type >= 8) return kNoIndex;
        const std::vector<uint32_t>& v = rules_->factions[ps.faction].automatic_corruption_upgrades;
        const auto i = static_cast<size_t>(type);
        return i < v.size() && v[i] < rules_->types.size() ? v[i] : kNoIndex;
    };
    for (PlayerState& ps : players_) {
        if (ps.faction >= rules_->factions.size()) continue;
        if (const uint32_t t = faction_upgrade(ps, new_type); t != kNoIndex) add(ps, t);
        if (const uint32_t t = faction_upgrade(ps, old_type); t != kNoIndex) remove(ps, t);
    }
    if (!valid_player(player)) return;
    PlayerState& ps = players_[static_cast<size_t>(player)];
    if (const uint32_t t = corruption_tactical_upgrade(planet, new_type); t != kNoIndex) add(ps, t);
    if (const uint32_t t = corruption_tactical_upgrade(planet, old_type); t != kNoIndex) remove(ps, t);
}

std::vector<uint32_t> GalacticSim::planet_upgrades(int32_t player, PlanetIndex planet) const {
    std::vector<uint32_t> out;
    if (!valid_player(player)) return out;
    for (const auto& [pl, t] : players_[static_cast<size_t>(player)].planet_upgrades)
        if (pl == planet) out.push_back(t);
    return out;
}

int32_t GalacticSim::first_corruption_player() const {
    for (size_t i = 0; i < players_.size(); ++i)
        if (benefits(static_cast<int32_t>(i))) return static_cast<int32_t>(i);
    return kNoPlayer;
}

void GalacticSim::corruption_unlocks(PlanetIndex planet, int8_t old_type, int32_t old_player) {
    if (!valid_planet(planet)) return;
    const uint32_t old_unlock = corruption_unlock(planet, old_type);
    if (old_unlock != kNoIndex) remove_unlock(old_player, old_unlock);
    const PlanetState& p = planets_[planet];
    const uint32_t unlock = corruption_unlock(planet, p.corruption);
    if (unlock != kNoIndex && valid_player(p.corrupting_player) && build_cost_for(p.corrupting_player, planet, unlock) > 0)
        unlock_type(p.corrupting_player, unlock, 4);
}

void GalacticSim::launch_reveal(PlanetIndex planet, ObjectHandle unit) {
    if (!valid_planet(planet) || !store_->exists(unit)) return;
    const uint32_t type = static_cast<uint32_t>(store_->type(unit));
    if (type >= rules_->types.size()) return;
    float r = rules_->types[type].influence_range;
    for (const uint32_t m : rules_->types[type].company_units)
        if (m < rules_->types.size()) r = std::max(r, rules_->types[m].influence_range);
    const int32_t id = static_cast<int32_t>(store_->id(unit));
    const auto add = [id](PlanetState& d) {  // 0x3fd9e0: unique set
        if (std::find(d.influence.begin(), d.influence.end(), id) == d.influence.end()) d.influence.push_back(id);
    };
    if (!(r > 0.0f)) {
        add(planets_[planet]);
        return;
    }
    const Vec3 c = planets_[planet].position;
    for (PlanetState& d : planets_) {
        if (!d.is_planet) continue;
        const float dx = d.position.x - c.x, dy = d.position.y - c.y, dz = d.position.z - c.z;
        if (dx * dx + dy * dy + dz * dz <= r * r) add(d);
    }
}

void GalacticSim::set_production_disabled(int32_t player, uint32_t type, bool disabled) {
    if (!valid_player(player)) return;
    std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].production_disabled;
    const auto it = std::find(v.begin(), v.end(), type);
    if (disabled && it == v.end()) {
        v.push_back(type);  // 0x27f710
        ++reveal_.meta_gen;
    }
    if (!disabled && it != v.end()) {
        v.erase(it);  // 0x2860b0
        ++reveal_.meta_gen;
    }
}

bool GalacticSim::production_disabled(int32_t player, uint32_t type) const {
    if (!valid_player(player)) return false;
    const std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].production_disabled;
    return std::find(v.begin(), v.end(), type) != v.end();
}

bool GalacticSim::build_locked(int32_t player, uint32_t type) const {
    if (!valid_player(player)) return false;
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (!ps.locked_types.empty() && type_locked(player, type)) return true;
    return type < rules_->types.size() && rules_->types[type].build_initially_locked && !type_unlocked(player, type);
}

void GalacticSim::hack_effect(int32_t player, PlanetIndex planet, ObjectHandle hacker, ObjectHandle weapon) {
    const int32_t q = store_->owner(weapon);
    const uint32_t wt = static_cast<uint32_t>(store_->type(weapon));
    emit_special(GalacticEventKind::SuperWeaponHacked, player, planet, hacker, wt, 0, q);
    lock_type(q, wt, true);                     // 1. Lock_Tech for the weapon's owner
    if (store_->alive(hacker)) despawn(hacker);  // 2. no respawn [H as read]
    begin_corruption_removal(planet, 5.0f);  // 3. 0x3f6770, 5 s (GRC 4.3); step 4's planet reset cancels it at once
    planet_destroy(planet, player);             // 4./5. (removes the weapon too; owner -> neutral)
}

bool GalacticSim::apply_hack(ObjectHandle hacker, int32_t player, PlanetIndex planet) {
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (ps.human) {  // the hack dialog (hero id, planet id); the confirmation is command kind 7
        emit_special(GalacticEventKind::SpecialDialog, player, planet, hacker, kNoIndex, 0, static_cast<int32_t>(kSpecialHack));
        return false;
    }
    if (!ps.ai) return false;
    const ObjectHandle w = hack_find_super_weapon(planet);
    if (!store_->alive(w)) return false;
    hack_effect(player, planet, hacker, w);  // AI: free [H]
    return true;
}

RejectReason GalacticSim::hack_execute(int32_t player, PlanetIndex planet, ObjectHandle hacker, float cost) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet)) return RejectReason::InvalidTarget;
    if (!store_->alive(hacker) || store_->owner(hacker) != player) return RejectReason::InvalidUnit;
    const float c = commands::requantize(kQuantAmount, cost);
    const ObjectHandle w = hack_find_super_weapon(planet);
    if (!store_->alive(w) || c > players_[static_cast<size_t>(player)].account.credits) {  // local error SFX [H]
        emit_special(GalacticEventKind::SpecialError, player, planet, hacker, kNoIndex, 0, -1);
        return store_->alive(w) ? RejectReason::CannotAfford : RejectReason::InvalidTarget;
    }
    add_credits(player, -c, false);  // notify off (A2K_T10_CREDIT_NOTIFY_RE Q3)
    hack_effect(player, planet, hacker, w);  // + SFXEvent_Hack_Success, hack particle effect (presentation)
    return RejectReason::None;
}

bool GalacticSim::planet_destroy_core(PlanetIndex planet, int32_t destroyer, int32_t event_value) {
    return planet_destroy_impl(planet, destroyer, event_value, false);
}

bool GalacticSim::planet_destroy_impl(PlanetIndex planet, int32_t destroyer, int32_t event_value, bool hack_orbit) {
    if (!valid_planet(planet) || planets_[planet].destroyed) return false;
    const int32_t old_owner = planets_[planet].owner;
    emit_special(GalacticEventKind::PlanetDestroyed, destroyer, planet, planets_[planet].object, kNoIndex, event_value, old_owner);
    {
        PlanetState& p = planets_[planet];
        p.clear_siphon();  // siphon fields cleared
        // galab §4 / §5 [M]: a destroyed planet gives no Galaxy_Wide_Upgrade / Reduce_Technology_Price bonus (both apply
        // paths test it); its holder loses them now.
        if (p.bonus_holder != kNoPlayer) {
            const int32_t holder = p.bonus_holder;
            p.bonus_holder = kNoPlayer;
            refresh_tech_cost(holder);
        }
    }
    auto remove = [this, planet](ObjectHandle h) {
        if (!store_->alive(h)) return;
        if (is_hero_type(static_cast<uint32_t>(store_->type(h)))) schedule_hero_respawn(h, planet, 0.0f);  // default time
        destroy_object(h);
    };
    if (hack_orbit) {  // hack extra 0x4b7860: orbiting objects D +0xc8 (reverse; includes the hacked super weapon)
        const std::vector<uint32_t> orbit(planets_[planet].orbit.begin(), planets_[planet].orbit.end());
        for (size_t i = orbit.size(); i-- > 0;) {
            const uint32_t f = orbit[i];
            if (!fleets_[f].alive) continue;
            const std::vector<ObjectHandle> members = fleets_[f].contents;
            for (size_t k = members.size(); k-- > 0;) remove(members[k]);
            if (fleets_[f].alive) kill_fleet(f);
        }
    }
    {  // special structures (D +0x158), reverse
        const std::vector<ObjectHandle> s = planets_[planet].structures;
        for (size_t k = s.size(); k-- > 0;) remove(s[k]);
    }
    set_corruption(planet, kCorruptionNone, kNoPlayer);  // with notifications
    planets_[planet].destroyed = true;                   // income: Planet_Destroyed_Credit_Value
    ++reveal_.meta_gen;
    {  // surface objects D +0xe0 (reverse; heroes respawn at the default time)
        const std::vector<ObjectHandle> s = planets_[planet].surface;
        for (size_t k = s.size(); k-- > 0;) remove(s[k]);
    }
    return true;
}

bool GalacticSim::planet_destroy(PlanetIndex planet, int32_t destroyer) {
    // The hack path 0x61b790: the core with the orbit removal (inside, at its old place), then starbase and owner.
    if (!planet_destroy_impl(planet, destroyer, 0, true)) return false;
    if (store_->alive(planets_[planet].starbase)) destroy_object(planets_[planet].starbase);  // 0x4bda40
    // Owner := the NEUTRAL faction's player (0x3f8060); the leaning follows so the derivation keeps it.
    PlanetState& p = planets_[planet];
    p.leaning = neutral_player_;
    if (p.owner != neutral_player_) {
        const int32_t old = p.owner;
        p.owner = neutral_player_;
        p.control = 0.0f;
        on_owner_change(planet, old);
    }
    return true;
}

}  // namespace alamo::galactic
