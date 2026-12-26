#include <algorithm>
#include <climits>

#include "alamo/core/frames.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/galactic/campaign.hpp"

namespace alamo::galactic {

namespace {

// round half away from zero of a float to int (cost > 0 here), saturating.
int32_t round_cost(float v) {
    if (v >= 2147483520.0f) return INT32_MAX;
    if (v <= -2147483520.0f) return INT32_MIN;
    return v >= 0.0f ? static_cast<int32_t>(v + 0.5f) : -static_cast<int32_t>(-v + 0.5f);
}

}  // namespace

// ---- black market (P4 1) ----------------------------------------------------------------------------------------------

std::vector<BlackMarketOffer> GalacticSim::offers_with(const SpecialAbilityDef* a, int32_t player, PlanetIndex planet) const {
    std::vector<BlackMarketOffer> out;
    if (!valid_player(player) || !valid_planet(planet)) return out;
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    const PlanetState& p = planets_[planet];
    const uint32_t xf = valid_player(p.owner) ? players_[static_cast<size_t>(p.owner)].faction : kNoIndex;
    const bool tut = ps.bm_tutorial;
    // m(P) = 0x281960: 1.0 + the fold of the timed-modifier list, floored at 0.0001 [M] (the S3 m_techupg value).
    const float m = std::max(0.0001f, ps.tech_cost_mult);
    const float pm = a ? a->price_modifier : 1.0f;
    const float planet_mod = special().type(p.type).black_market_modifier;
    for (uint32_t i = 0; i < special().items.size(); ++i) {
        const BlackMarketItemDef& it = special().items[i];
        if (it.faction != kNoIndex && xf != kNoIndex && xf != it.faction) continue;
        const int32_t base = tut ? it.tutorial_base_cost : it.base_cost;
        const int32_t tech_i = tut ? it.tutorial_tech_level : it.tech_level;
        float price = tut ? static_cast<float>(base) : (static_cast<float>(base) + planet_mod) * pm * m;
        float u = 1.0f;
        if (it.faction != kNoIndex) {
            // Single player [H] (the multiplayer human branch, max tech over the other players, is not modelled): the
            // first player of the item's faction with tech < the item's tech sets the uncommon factor.
            for (size_t q = 0; q < players_.size(); ++q)
                if (players_[q].faction == it.faction && player_tech(static_cast<int32_t>(q)) < tech_i) {
                    u = it.uncommon_price_multiplier;
                    break;
                }
        }
        price = std::max(0.0f, price * u);
        BlackMarketOffer o;
        o.item = i;
        o.price = price;
        o.purchased = bm_has_item(player, i);
        out.push_back(o);
    }
    return out;
}

std::vector<BlackMarketOffer> GalacticSim::bm_offers(int32_t player, PlanetIndex planet, ObjectHandle hero) const {
    const SpecialAbilityDef* a = nullptr;
    if (store_->exists(hero))
        for (uint32_t ai : special_type(hero).abilities)
            if (special().abilities[ai].cls == SpecialAbilityClass::BlackMarket) {
                a = &special().abilities[ai];
                break;
            }
    return offers_with(a, player, planet);
}

std::span<const uint32_t> GalacticSim::bm_purchased(int32_t player) const {
    if (!valid_player(player)) return {};
    return players_[static_cast<size_t>(player)].bm_purchased;
}

bool GalacticSim::bm_has_item(int32_t player, uint32_t item) const {
    if (!valid_player(player)) return false;
    const std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].bm_purchased;
    return std::find(v.begin(), v.end(), item) != v.end();
}

bool GalacticSim::bm_allows_unit_ability(int32_t player, uint32_t ability_name_crc, bool must_be_bought) const {
    if (!must_be_bought) return true;
    bool listed = false;
    for (uint32_t i = 0; i < special().items.size(); ++i) {
        const std::vector<uint32_t>& c = special().items[i].ability_crcs;
        if (std::find(c.begin(), c.end(), ability_name_crc) == c.end()) continue;
        listed = true;
        if (bm_has_item(player, i)) return true;
    }
    return !listed;
}

bool GalacticSim::bm_allows_special_ability(int32_t player, uint32_t ability_name_crc, bool must_be_bought) const {
    return bm_allows_unit_ability(player, ability_name_crc, must_be_bought);  // same rule (0x39b0b0) [H]
}

bool GalacticSim::bm_purchase(int32_t player, PlanetIndex planet, ObjectHandle hero, uint32_t item, float price, float seconds) {
    // 0x61ab60 [H]: price > credits -> nothing; else charge, add (append if absent), SFX (UI), hero departure.
    if (price > players_[static_cast<size_t>(player)].account.credits) return false;
    add_credits(player, -price, false);  // notify off (A2K_T10_CREDIT_NOTIFY_RE Q3)
    std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].bm_purchased;
    if (std::find(v.begin(), v.end(), item) == v.end()) v.push_back(item);
    emit_special(GalacticEventKind::BlackMarketPurchase, player, planet, hero, kNoIndex, static_cast<int32_t>(item),
                 players_[static_cast<size_t>(player)].human ? 1 : 0);
    hero_depart(hero, planet, seconds);
    return true;
}

bool GalacticSim::apply_black_market(const SpecialAbilityDef& a, ObjectHandle hero, int32_t player, PlanetIndex planet) {
    // vf30 0x61a4a0 [H].
    const PlanetState& p = planets_[planet];
    if (!faction_pairing(player, p.owner)) {  // 1.
        emit_special(GalacticEventKind::SpecialError, player, planet, hero, kNoIndex, 0, -1);
        return false;
    }
    const std::vector<BlackMarketOffer> offers = offers_with(&a, player, planet);  // 2.
    float r = 0.0f;  // 3. respawn time (0 -> default respawn)
    const int32_t t = player_tech(player);
    if (t >= 1 && t <= 5 && !a.bm_min_respawn.empty() && static_cast<size_t>(t) <= a.bm_min_respawn.size())
        r = rng_->inline_range_float(a.bm_min_respawn[static_cast<size_t>(t - 1)], a.bm_max_respawn[static_cast<size_t>(t - 1)]);
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (ps.human) {  // 4. the dialog (offers, R, buyer, planet); the purchase is command kind 4
        emit_special(GalacticEventKind::SpecialDialog, player, planet, hero, kNoIndex,
                     static_cast<int32_t>(commands::quantize(kQuantDuration, r)), static_cast<int32_t>(kSpecialBlackMarket));
        return false;
    }
    if (!ps.ai) return false;  // 6. remote human
    // 5. AI: offers with 0 < price <= credits, item set, offer order (purchased items NOT excluded [H]); weight =
    // price; one Get_Float(0, total) [M args]; first cumulative >= r.
    std::vector<size_t> cand;
    std::vector<float> cum;
    float total = 0.0f;
    for (size_t i = 0; i < offers.size(); ++i) {
        if (offers[i].item == kNoIndex || offers[i].price <= 0.0f || offers[i].price > ps.account.credits) continue;
        total += offers[i].price;
        cand.push_back(i);
        cum.push_back(total);
    }
    if (cand.empty()) return false;  // [inferred]: nothing affordable, nothing applied (no draw)
    const float x = rng_->inline_range_float(0.0f, total);
    size_t pick = cand.size() - 1;
    for (size_t k = 0; k < cum.size(); ++k)
        if (cum[k] >= x) {
            pick = k;
            break;
        }
    const BlackMarketOffer& o = offers[cand[pick]];
    bm_purchase(player, planet, hero, o.item, o.price, r);
    return true;
}

RejectReason GalacticSim::bm_execute_purchase(int32_t player, PlanetIndex planet, ObjectHandle hero, uint32_t item, float price,
                                             float respawn_seconds) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet)) return RejectReason::InvalidTarget;
    // "Cannot complete black market action because the buyer no longer exists!" [H]; owner test [port].
    if (!store_->alive(hero) || store_->owner(hero) != player) return RejectReason::InvalidUnit;
    if (item >= special().items.size()) return RejectReason::Malformed;
    const float q_price = commands::requantize(kQuantAmount, price);  // COMMANDS 3.2 local round-trip [H]
    const float q_seconds = commands::requantize(kQuantDuration, respawn_seconds);
    return bm_purchase(player, planet, hero, item, q_price, q_seconds) ? RejectReason::None : RejectReason::CannotAfford;
}

bool GalacticSim::bm_give_item(int32_t player, std::string_view item_name) {
    const uint32_t i = special().find_item_by_name(item_name);
    if (!valid_player(player) || i == kNoIndex) return false;
    std::vector<uint32_t>& v = players_[static_cast<size_t>(player)].bm_purchased;
    if (std::find(v.begin(), v.end(), i) == v.end()) v.push_back(i);
    return true;
}

void GalacticSim::set_bm_tutorial(int32_t player, bool on) {
    if (valid_player(player)) players_[static_cast<size_t>(player)].bm_tutorial = on;
}
void GalacticSim::set_sabotage_tutorial(int32_t player, bool on) {
    if (valid_player(player)) players_[static_cast<size_t>(player)].sabotage_tutorial = on;
}

// ---- sabotage (P4 2) --------------------------------------------------------------------------------------------------

std::vector<uint8_t> GalacticSim::sabotage_options_of(const SpecialAbilityDef& a, PlanetIndex planet, int32_t player) const {
    std::vector<uint8_t> out;
    if (!valid_planet(planet)) return out;
    if (story_.gates.has(planet, StoryGates::kNoSabotage)) return out;  // RESTRICT_SABOTAGE (STY1)
    const PlanetState& p = planets_[planet];
    bool has_structure = false;
    for (ObjectHandle s : p.structures) has_structure = has_structure || store_->alive(s);
    if (a.sabotage_can[0] && ground_base_level(planet) > 0) out.push_back(kSabotageGroundBase);
    if (a.sabotage_can[1] && p.starbase_level > 0) out.push_back(kSabotageStarbase);
    if (a.sabotage_can[2] && (!p.queue[0].empty() || !p.queue[1].empty())) out.push_back(kSabotageProduction);
    if (a.sabotage_can[3] && p.corruption != kCorruptionNone && has_structure) out.push_back(kSabotageSpecialStructure);
    if (a.sabotage_can[4] && faction_pairing(player, p.owner)) out.push_back(kSabotageHalt);
    return out;
}

std::vector<uint8_t> GalacticSim::sabotage_options(PlanetIndex planet, ObjectHandle saboteur) const {
    if (!store_->exists(saboteur)) return {};
    for (uint32_t ai : special_type(saboteur).abilities)
        if (special().abilities[ai].cls == SpecialAbilityClass::Sabotage)
            return sabotage_options_of(special().abilities[ai], planet, store_->owner(saboteur));
    return {};
}

int32_t GalacticSim::sabotage_cost_with(const SpecialAbilityDef* a, int32_t player, PlanetIndex planet, ObjectHandle structure) const {
    if (!valid_planet(planet) || !store_->exists(structure)) return -1;
    const TypeSpecial& ts = special_type(structure);
    if (valid_player(player) && players_[static_cast<size_t>(player)].sabotage_tutorial)
        return ts.tutorial_sabotage_cost;  // tutorial GUI cost, unscaled [H]
    if (ts.sabotage_cost <= 0) return -1;
    const float factor = a ? a->cost_increase_factor : 2.0f;
    float f = 1.0f;
    for (int32_t i = 0; i < planets_[planet].sabotage_count; ++i) f *= factor;  // powf(factor, n) [port]
    const int32_t cost = round_cost(static_cast<float>(ts.sabotage_cost) * f);
    return cost <= 0 ? -1 : cost;
}

int32_t GalacticSim::sabotage_cost(int32_t player, PlanetIndex planet, ObjectHandle structure, ObjectHandle saboteur) const {
    // The dialog uses the saboteur's first ability named in Activated_Sabotage_Ability_Names [H]; else its first sabotage
    // ability; else the default factor 2.0 [inferred].
    const SpecialAbilityDef* a = nullptr;
    if (store_->exists(saboteur)) {
        for (uint32_t ai : special_type(saboteur).abilities) {
            const SpecialAbilityDef& d = special().abilities[ai];
            if (d.cls != SpecialAbilityClass::Sabotage) continue;
            const auto& names = special().activated_sabotage;
            if (std::find(names.begin(), names.end(), d.name) != names.end()) {
                a = &d;
                break;
            }
            if (!a) a = &d;
        }
    }
    return sabotage_cost_with(a, player, planet, structure);
}

std::vector<SabotageTarget> GalacticSim::sabotage_targets(int32_t player, PlanetIndex planet, ObjectHandle saboteur) const {
    std::vector<SabotageTarget> out;
    if (!valid_planet(planet)) return out;
    // Rows (0x3e6ff0): ground special structures then orbital ones with cost >= 1 [H]; the port has one structure list
    // (no orbital special-structure list) [port].
    for (ObjectHandle s : planets_[planet].structures) {
        if (!store_->alive(s)) continue;
        const int32_t c = sabotage_cost(player, planet, s, saboteur);
        if (c < 1) continue;
        SabotageTarget t;
        t.structure = s;
        t.type = static_cast<uint32_t>(store_->type(s));
        t.cost = c;
        out.push_back(t);
    }
    return out;
}

void GalacticSim::destroy_structure_sabotage(PlanetIndex planet, ObjectHandle structure, int32_t player, bool story) {
    const uint32_t type = static_cast<uint32_t>(store_->type(structure));
    destroy_object(structure);  // 0x4bb420, then ground production re-checked against the new level
    reevaluate_queue(planet, kGroundQueue, ground_base_level(planet));
    if (story) emit_special(GalacticEventKind::GalacticSabotage, player, planet, {}, type, kSabotageSpecialStructure, -1);
}

bool GalacticSim::apply_sabotage(const SpecialAbilityDef& a, ObjectHandle saboteur, int32_t player, PlanetIndex planet, bool* story) {
    // vf30 0x5b1920 [H].
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (!ps.human && !ps.ai) return false;  // 1. (a human is the local player in the port's SP model)
    // mcx6 ENABLE_SABOTAGE off (STORY_REWARDS_GALACTIC §1.21, 0x2e6770): the human's sabotage slot is never offered, so
    // a human sabotage does not start [port: the slot test sits in the GUI; the sim refuses the use]. The AI ignores it.
    if (ps.human && !story_.gates.sabotage_enabled) return false;
    const std::vector<uint8_t> opts = sabotage_options_of(a, planet, player);
    if (opts.empty()) {  // 2.
        emit_special(GalacticEventKind::SpecialError, player, planet, saboteur, kNoIndex, 0, -1);
        return false;
    }
    const uint8_t k = opts[static_cast<size_t>(rng_->range_int(0, static_cast<int32_t>(opts.size()) - 1))];  // 3. no draw when n = 1
    PlanetState& p = planets_[planet];
    if (special().type(p.type).planet_vigilance && special_type(saboteur).generic_hero) {  // 4. vigilance
        emit_special(GalacticEventKind::SabotageVigilance, player, planet, saboteur, kNoIndex, 0, p.owner);
        const float r = rng_->inline_range_float(a.min_respawn, a.max_respawn);  // vf12: one synced draw
        if (r > 0.0f) schedule_hero_respawn(saboteur, planet, r);
        destroy_object(saboteur);  // killed (0x391310)
        if (story) *story = false;  // #62: no 0x3284c0 on this branch (0x5b1920 [H])
        return true;
    }
    bool ok = false;
    switch (k) {
    case kSabotageGroundBase: {
        // 0x5b2910: the queued base upgrade cancelled (0x5b1d40), the base replaced by its Prev_Level_Base or destroyed.
        // 0x5b1d40 [H] cancels one entry through 0x4035d0 (the last queued entry of the base-upgrade type, refund 1 to the
        // planet owner through 0x4023d0, and the cancel line voiced). [port: Gabriel, #325; tier 1 (credits)] the port has
        // no base-level chain (the ground base level is the structure count), so the entry that stands for the base
        // upgrade is the last queued ground structure, refunded through cancel() to the entry's player: the planet owner,
        // since only the owner queues at a planet and an owner change wipes the queue. The newest structure goes.
        auto& g = p.queue[kGroundQueue];
        for (size_t i = g.size(); i-- > 0;)
            if (rules_->types[g[i].type].kind == UnitKind::GroundStructure) {
                (void)cancel(g[i].player, planet, kGroundQueue, static_cast<uint32_t>(i), true);
                break;
            }
        for (size_t i = p.structures.size(); i-- > 0;)
            if (is_live_ground_structure(p.structures[i])) {
                destroy_object(p.structures[i]);
                ok = true;
                break;
            }
        reevaluate_queue(planet, kGroundQueue, ground_base_level(planet));
        break;
    }
    case kSabotageStarbase: {  // 0x5b3b60: the starbase becomes its Prev_Level_Base, or is destroyed (level 0)
        if (!store_->alive(p.starbase)) break;
        const uint32_t prev = special_type(p.starbase).prev_level_base;
        ok = replace_starbase(planet, prev < rules_->types.size() ? prev : kNoIndex);
        break;
    }
    case kSabotageProduction: {  // 0x5b2f50: head of queue 1, else queue 0 (0x403900; no refund [inferred])
        for (uint32_t q : {1u, 0u})
            if (!p.queue[q].empty()) {
                ok = cancel(p.queue[q][0].player, planet, q, 0, false) == RejectReason::None;
                break;
            }
        break;
    }
    case kSabotageSpecialStructure: {  // 0x5b32c0
        if (ps.human) {  // the sabotage dialog; the choice is command kind 5
            emit_special(GalacticEventKind::SpecialDialog, player, planet, saboteur, kNoIndex, 0, static_cast<int32_t>(kSpecialSabotage));
            return false;
        }
        // AI: live structures in list order with cost <= credits (cost -1 counts as affordable) [H], one Get_Int(0, n-1).
        std::vector<ObjectHandle> cand;
        for (ObjectHandle s : p.structures) {
            if (!store_->alive(s)) continue;
            const int32_t c = sabotage_cost_with(&a, player, planet, s);
            if (static_cast<float>(c) <= ps.account.credits) cand.push_back(s);
        }
        if (cand.empty()) break;  // [inferred]
        const ObjectHandle s = cand[static_cast<size_t>(rng_->range_int(0, static_cast<int32_t>(cand.size()) - 1))];
        destroy_structure_sabotage(planet, s, player, false);  // no story event, no departure here (P4 6.1 does it)
        ++p.sabotage_count;
        // [H quirk kept] the cost is subtracted from P +0x7C, the per-tick stat accumulator, not from the credits: the AI is
        // not charged.
        ok = true;
        break;
    }
    case kSabotageHalt: {  // 0x5b2450: halt-list entry, expiry now + int(FPS * duration + 0.5), -1 = permanent [H]
        const int32_t until = a.halt_duration == -1.0f ? INT32_MAX : frame_ + frames_trunc(30.0f * a.halt_duration + 0.5f);
        set_credit_halt(planet, until);  // [port] the keyed halt list folds into PlanetState::halt_until
        ok = true;
        break;
    }
    default: break;
    }
    return ok;
}

RejectReason GalacticSim::sabotage_execute_structure(int32_t player, PlanetIndex planet, ObjectHandle saboteur, ObjectHandle structure,
                                                    float cost, float respawn_seconds) {
    // 0x5b21a0(structure, cost, R, saboteur, planet, story = 0) [H].
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet)) return RejectReason::InvalidTarget;
    if (story_.gates.has(planet, StoryGates::kNoSabotage)) return RejectReason::NotAllowed;  // RESTRICT_SABOTAGE (STY1)
    // mcx6 ENABLE_SABOTAGE off: the dialog confirm 0x3cf2e0 queues no command for the human (§1.21).
    if (players_[static_cast<size_t>(player)].human && !story_.gates.sabotage_enabled) return RejectReason::NotAllowed;
    if (!store_->alive(saboteur) || store_->owner(saboteur) != player) return RejectReason::InvalidUnit;
    const float c = commands::requantize(kQuantAmount, cost);
    const float r = commands::requantize(kQuantDuration, respawn_seconds);
    if (c > players_[static_cast<size_t>(player)].account.credits) return RejectReason::CannotAfford;
    PlanetState& p = planets_[planet];
    if (!store_->alive(structure) || std::find(p.structures.begin(), p.structures.end(), structure) == p.structures.end())
        return RejectReason::InvalidTarget;
    destroy_structure_sabotage(planet, structure, player, true);  // story GALACTIC_SABOTAGE with the structure type
    add_credits(player, -c, false);  // notify off (A2K_T10_CREDIT_NOTIFY_RE Q3)
    if (r >= 0.0f) schedule_hero_respawn(saboteur, planet, r);  // R = 0 -> Default_Hero_Respawn_Time
    if (store_->alive(saboteur)) despawn(saboteur);
    ++p.sabotage_count;  // (Sabotage_Particle_Effect, SFXEvent_Sabotage_Success: presentation)
    return RejectReason::None;
}

bool GalacticSim::sabotage_structure_reward(PlanetIndex planet, uint32_t type) {
    if (!valid_planet(planet)) return false;
    PlanetState& p = planets_[planet];
    for (ObjectHandle s : p.structures)
        if (store_->alive(s) && static_cast<uint32_t>(store_->type(s)) == type) {
            destroy_structure_sabotage(planet, s, kNoPlayer, true);  // no cost, no saboteur, still event 0x39 [H]
            ++p.sabotage_count;
            return true;
        }
    return false;
}

}  // namespace alamo::galactic
