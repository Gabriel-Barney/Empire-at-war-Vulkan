#include "alamo/galactic/conflicts.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

#include "alamo/galactic/bounty.hpp"

namespace alamo::galactic {

// ---- auto-resolve ----

bool company_team_lost(const ConflictRules& rules, uint32_t company_type, std::span<const uint32_t> dead_member_types) {
    if (!rules.type(company_type).company) return false;
    // §13: the kill branch is reached through "hero defeated" 0x3a01f0, so only a hero member's death counts [port:
    // Is_Named_Hero; FoC's flagged members are all named heroes].
    for (const uint32_t t : dead_member_types)
        if (rules.type(t).respawn_whole_team && rules.type(t).hero) return true;
    return false;
}

std::vector<CompanyShip> company_ships(const ConflictRules& rules, uint32_t company_type, std::span<const uint32_t> members) {
    CompanyShip transport{rules.type(company_type).space_transport, {}};
    std::vector<CompanyShip> out;
    for (const uint32_t m : members)
        if (const uint32_t own = rules.type(m).unique_space_unit; own != kNoIndex) out.push_back({own, {m}});
        else transport.members.push_back(m);
    if (!transport.members.empty()) out.insert(out.begin(), std::move(transport));
    return out;
}

// `space`: [port] the space-only rule that a TRANSPORT combatant fires no own shot (0x60d2a0) lives in make_ar_cargo (the
// port has no transport objects), so the battle kind no longer changes the combatant.
ArCombatant make_ar_combatant(const GalacticRules& galactic, const ConflictRules& rules, uint32_t t, int32_t owner,
                              [[maybe_unused]] bool space, int32_t tech, const std::vector<uint32_t>* survivors) {
    const auto& ti = galactic.types;
    const ConflictTypeInfo& ct = rules.type(t);
    ArCombatant c;
    c.owner = owner;
    c.own_power = t < ti.size() ? ti[t].ai_combat_power : 0.0f;
    c.hero = ct.hero;
    c.super_killer = ct.super_killer;
    c.strength_bonus = ct.strength_bonus;  // Q9: the representative type's pairs (0x60c710)
    uint64_t first_cats = ct.categories;
    bool first = true;
    // a company that lost members fights with its survivors (one piece per surviving member type, in order).
    std::vector<std::pair<uint32_t, int32_t>> members = ct.members;
    if (survivors) {
        members.clear();
        for (const uint32_t m : *survivors) {
            if (!members.empty() && members.back().first == m) ++members.back().second;
            else members.emplace_back(m, 1);
        }
    }
    // #193 (0x60b0d0 / 0x60a140 [H]): a combatant counts its type's P once, in the vector and in the survival cost. A type
    // with Squadron_Units / Company_Units members has the members' summed P (the post-load pass 0x377500 [H]) and, as one
    // piece, their combined categories [M]; a company that lost members, its survivors'.
    ArPiece own;
    own.type = t;
    own.name = t < ti.size() ? std::string_view(ti[t].name) : std::string_view();
    if (members.empty()) {
        own.categories = ct.categories;
        own.power = c.own_power;
    }
    for (const auto& [mt, n] : members) {
        const ConflictTypeInfo& mi = rules.type(mt);
        own.categories |= mi.categories;
        own.power += static_cast<float>(n) * (mt < ti.size() ? ti[mt].ai_combat_power : 0.0f);
        c.hero = c.hero || mi.hero;
        c.super_killer = c.super_killer || mi.super_killer;
        if (first) first_cats = mi.categories;
        first = false;
    }
    c.pieces.push_back(own);
    c.super = rules.super_category != 0 && (first_cats & rules.super_category) != 0;
    // #193 (docs/re/AUTORESOLVE_FIRE_AND_HANGARS.md): P(x) and CategoryMask of a type as one firing piece. A type with
    // Squadron_Units / Company_Units members has its members' summed P (the post-load pass 0x377500 writes it into the
    // type [H], so it equals the type's own P on real data) and their categories [M]; any other type its own.
    const auto piece_of = [&](uint32_t x) {
        ArPiece p;
        p.type = x;
        p.name = x < ti.size() ? std::string_view(ti[x].name) : std::string_view();
        const ConflictTypeInfo& xi = rules.type(x);
        if (xi.members.empty()) {
            p.categories = xi.categories;
            p.power = x < ti.size() ? ti[x].ai_combat_power : 0.0f;
        } else {
            for (const auto& [mt, n] : xi.members) {
                p.categories |= rules.type(mt).categories;
                p.power += static_cast<float>(n) * (mt < ti.size() ? ti[mt].ai_combat_power : 0.0f);
            }
        }
        return p;
    };
    // Starting_Spawned_Units at the owner's tech level, falling back to lower levels; none above level 5 (0x60b0d0 [H]).
    int32_t slot = -1;
    if (tech >= 0 && static_cast<size_t>(tech) < ct.spawned.size())
        for (int32_t k = tech; k >= 0 && slot < 0; --k)
            if (!ct.spawned[static_cast<size_t>(k)].empty()) slot = k;
    if (slot >= 0)
        for (const auto& [st, n] : ct.spawned[static_cast<size_t>(slot)]) {
            ArPiece p = piece_of(st);
            p.power *= static_cast<float>(n);
            c.spawned.push_back(p);
        }
    // The one shot (0x60d2a0 [H], land and space): the first spawned entry at the P of one member, else the combatant's own
    // piece.
    c.shot = slot >= 0 ? piece_of(ct.spawned[static_cast<size_t>(slot)].front().first) : own;
    return c;
}

ArCombatant make_ar_planet(const GalacticRules& galactic, const ConflictRules& rules, int32_t owner,
                           const std::vector<uint32_t>& built) {
    const auto& ti = galactic.types;
    ArCombatant c;
    c.owner = owner;
    c.planet = true;
    for (const uint32_t t : built) {
        if (t >= ti.size()) continue;  // 0x4b8090 returns null for an unknown type: skipped
        ArPiece p;
        p.type = t;
        p.name = ti[t].name;
        p.categories = rules.type(t).categories;
        p.power = ti[t].ai_combat_power;
        c.pieces.push_back(p);
    }
    if (!c.pieces.empty()) c.shot = c.pieces.front();
    return c;
}

AutoResolveInput::Cargo make_ar_cargo(const GalacticRules& galactic, const ConflictRules& rules, uint32_t company, int32_t owner,
                                      int32_t tech) {
    AutoResolveInput::Cargo cargo{owner, rules.type(company).hero};
    uint32_t fights = company;
    for (const auto& member : rules.type(company).members)
        if (const uint32_t unique = rules.type(member.first).unique_space_unit; unique < galactic.types.size()) {
            fights = unique;
            break;
        }
    ArCombatant c = make_ar_combatant(galactic, rules, fights, owner, true, tech);
    const uint32_t transport = galactic.types[company].company_transport;
    if (transport < galactic.types.size() && c.pieces.front().power < galactic.types[transport].ai_combat_power) return cargo;
    cargo.ground_shot = fights == company && c.spawned.empty();
    cargo.stand_in = std::move(c);
    return cargo;
}

ArCombatant ConflictManager::combatant_of(ObjectHandle h, bool space) const {
    const auto& store = sim_->store();
    const int32_t owner = store.owner(h);
    return make_ar_combatant(sim_->rules(), *rules_, static_cast<uint32_t>(store.type(h)), owner, space, tech_of(owner),
                             sim_->company_survivors(h));
}

int32_t ConflictManager::tech_of(int32_t player) const {
    const auto& players = sim_->players();
    return player >= 0 && static_cast<size_t>(player) < players.size() ? players[static_cast<size_t>(player)].tech_level : -1;
}

void ConflictManager::auto_setup(const ConflictInfo& head, bool from_tactical) {
    ar_in_ = AutoResolveInput{};
    ar_objects_.clear();
    ar_cargo_.clear();
    const bool space = head.kind == ConflictKind::Space;
    ar_in_.space = space;
    ar_in_.from_tactical = from_tactical;  // +0x3e
    ar_in_.attacker = head.attacker;
    for (int32_t p : {head.defender, head.attacker}) {
        ArSideInfo s;
        s.player = p;
        s.ai = !human(p);
        const uint32_t f = p >= 0 && static_cast<size_t>(p) < sim_->players().size() ? sim_->players()[static_cast<size_t>(p)].faction : kNoIndex;
        s.playable = f < sim_->rules().factions.size() && sim_->rules().factions[f].is_playable;
        ar_in_.players.push_back(s);
    }
    const PlanetState& planet = sim_->planets()[head.planet];
    auto add = [this, space](ObjectHandle h) {
        ar_in_.combatants.push_back(combatant_of(h, space));
        ar_objects_.push_back(h);
    };
    if (space) {
        for (int32_t p : {head.defender, head.attacker})
            for (ObjectHandle h : orbit_units(head.planet, p)) add(h);
        const auto& store = sim_->store();
        const auto& types = sim_->rules().types;
        // #1492, #2151: shipyards and secondary stations fight only inside a battle (0x609270). From the map, 0x2ad100
        // lists the orbiting fleets and 0x608080 adds the planet as its primary base alone. The structure list
        // also holds ground buildings and zero-power campaign markers. The primary base rolls separately.
        if (from_tactical)
            for (ObjectHandle h : planet.structures) {
                if (!store.alive(h) || (store.owner(h) != head.defender && store.owner(h) != head.attacker)) continue;
                const auto t = static_cast<uint32_t>(store.type(h));
                if (t < types.size() && is_orbital_structure_type(types[t]) && types[t].ai_combat_power > 0.0f) add(h);
            }
        if (sim_->store().alive(planet.starbase) && planet.starbase_level > 0 &&
            (planet.starbase_owner == head.defender || planet.starbase_owner == head.attacker)) {
            ArCombatant c = combatant_of(planet.starbase, true);
            uint32_t t = static_cast<uint32_t>(sim_->store().type(planet.starbase));
            for (int guard = 0; guard < 16 && t < sim_->rules().types.size(); ++guard) {
                c.starbase.push_back({t, sim_->rules().types[t].ai_combat_power});
                t = rules_->type(t).lower_starbase;
            }
            ar_in_.combatants.push_back(std::move(c));
            ar_objects_.push_back(planet.starbase);
        }
        for (int32_t p : {head.defender, head.attacker})
            for (ObjectHandle h : orbit_cargo(head.planet, p)) {
                const auto company = static_cast<uint32_t>(sim_->store().type(h));
                if (from_tactical) ar_in_.cargo.push_back({p, rules_->type(company).hero});
                else ar_in_.cargo.push_back(make_ar_cargo(sim_->rules(), *rules_, company, p, tech_of(p)));
                ar_cargo_.push_back(h);
            }
    } else {
        // #558, #2157 (Add_Object 0x608080 [H]): the planet's BaseCombatantClass, its surface list, then every ground structure
        // with the combatant interface, without the units' land test. The planet fights with its persisted built objects.
        // [port] the planet fights for the defender even when another player owns it (retail adds it on its owner's
        // side), and only the defender's structures fight: they then still fall with a lost battle and the landing is not
        // blocked (tier 2, parity_autoresolve; the shipped campaigns' land defender is the planet owner). The pick's hero test 0x38fa20 is
        // recursive over the planet's contents [M]; the port's planet holds no hero (tier 2, parity_autoresolve).
        std::vector<uint32_t> built;  // every record, whatever its owner: 0x60b0d0 reads the types only [H]
        for (const PersistedBuiltObject& b : planet.built_objects) built.push_back(b.type);
        ar_in_.combatants.push_back(make_ar_planet(sim_->rules(), *rules_, head.defender, built));
        ar_objects_.push_back(ObjectHandle{});  // the planet is not an object of the store
        for (ObjectHandle h : surface_units(head.planet, head.defender)) add(h);
        const auto& store = sim_->store();
        for (ObjectHandle h : planet.structures)
            if (sim_->is_live_ground_structure(h) && store.owner(h) == head.defender && rules_->type(store.type(h)).combatant) add(h);
        const std::vector<ObjectHandle> cargo = orbit_cargo(head.planet, head.attacker);
        for (ObjectHandle h : head.units)
            if (std::find(cargo.begin(), cargo.end(), h) != cargo.end()) add(h);
    }
}

void ConflictManager::battle_loss(ObjectHandle h, PlanetIndex planet, bool tactical_mode) {
    sim_->hero_defeated(h, planet);
    if (tactical_mode) sim_->destroy_object(h);
    else sim_->destroy_object_auto_resolve(h);
}

void ConflictManager::auto_finish(const ConflictInfo& head, const ReportLoss& report_loss) {
    const AutoResolveResult& r = last_ar_;
    const bool space = head.kind == ConflictKind::Space;
    const PlanetIndex planet = head.planet;
    ConflictLogEntry e = log_entry(head, 1);
    // Record the type before destruction or starbase replacement invalidates the handle.
    const bool listed = human(head.attacker) || human(head.defender);
    const auto record_loss = [&](int32_t owner, ObjectHandle h) {
        (owner == head.attacker ? e.attacker_losses : e.defender_losses)++;
        const auto type = static_cast<uint32_t>(sim_->store().type(h));
        if (listed) e.losses.emplace_back(owner, type);
        if (report_loss) report_loss(owner, type);
    };
    e.winner = r.winner;
    e.loser = r.loser;
    e.retreating = r.retreating;
    e.rng_draws = r.draws;
    // OI galactic: survival roll listener (STRATEGIC_GAPS 1.1), before the objects are removed.
    if (on_survival_roll)
        for (size_t i = 0; i < ar_objects_.size() && i < r.survives.size(); ++i)
            if (sim_->store().exists(ar_objects_[i]))
                on_survival_roll(ar_in_.combatants[i].owner, static_cast<uint32_t>(sim_->store().type(ar_objects_[i])), r.survives[i] != 0);
    pay_auto_resolve_bounty(head, e);  // a2m r2, before the objects are removed
    // #558, #1617 (0x60a140): losing a planet's base clears its structures without the
    // death handler. Inside a battle the orbital combatants have already rolled. Only charge
    // losses still present in the list, and leave the ground garrison alone.
    const auto clear_structures = [&](int32_t owner) {
        const auto& store = sim_->store();
        const auto structures = sim_->planets()[planet].structures;  // destruction erases from the live list
        for (ObjectHandle h : structures) {
            if (!store.alive(h)) continue;
            // 0x4bb4a0 drains the entire orbital list, even if an entry changed hands.
            // A lost ground battle (0x4b7350) reaches the ground list only.
            if (space ? !is_orbital_structure_type(sim_->rules().types[store.type(h)])
                      : !sim_->is_live_ground_structure(h) || store.owner(h) != owner)
                continue;
            record_loss(store.owner(h), h);
            if (ar_in_.from_tactical) sim_->destroy_object(h);
            else sim_->destroy_object_auto_resolve(h);
        }
    };
    // Destroyed combatants, starbase level.
    for (size_t i = 0; i < ar_objects_.size(); ++i) {
        const ObjectHandle h = ar_objects_[i];
        const bool is_starbase = !ar_in_.combatants[i].starbase.empty();
        if (ar_in_.combatants[i].planet) {
            // #558 (0x60a140 -> 0x3f7430 -> 0x4b7350 [H]): a killed land planet clears its owner's ground structures
            // (not the death handler: no bounty, no hero respawn), removed as the battle's other losses are (battle_loss).
            // [port] each counts as a defender loss in the log, as the retail result screen lists them
            // (tools/parity/autoresolve_refs.json; tier 1).
            if (!r.survives[i]) clear_structures(ar_in_.combatants[i].owner);
            continue;
        }
        if (!sim_->store().alive(h)) continue;  // #2157: a ground structure that fell with its planet above
        if (!r.survives[i]) {
            const int32_t owner = ar_in_.combatants[i].owner;
            // #2156 (0x60a140 -> 0x3fe750 [H]): from the map a winner's base goes without a loss record. Inside a battle
            // the base is a unit like the others.
            if (!is_starbase || owner == r.loser || ar_in_.from_tactical) record_loss(owner, h);
            if (is_starbase) {
                sim_->replace_starbase(planet, kNoIndex);
                if (owner == r.loser) clear_structures(owner);
            } else {
                // mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §13): an auto-resolve kill runs Die 0x39bdb0 in galactic mode, whose
                // step 6 schedules the hero's respawn (0x48eb10, default time, the hero's planet). Q4: the tactical
                // Auto-resolve button kills in tactical mode, so its losses notify the story as a fought battle's do.
                battle_loss(h, planet, ar_in_.from_tactical);
            }
        } else if (is_starbase && sim_->store().alive(h) && r.starbase_type[i] != static_cast<uint32_t>(sim_->store().type(h))) {
            sim_->replace_starbase(planet, r.starbase_type[i]);
        }
    }
    // Loss records (BT §4.4 "Loss records for carried units", 0x60da50): a destroyed transport records one entry
    // per carried unit and none for its hull. The port has no transport objects (auto_resolve.hpp: each carried
    // ground unit is its own one-unit transport, ar_cargo_), and no entry of `combatants` carries cargo, so the
    // survival-roll kills above count 1 each and every cargo unit killed by the transport roll counts 1 here.
    for (size_t i = 0; i < ar_cargo_.size(); ++i)
        if (!r.cargo_survives[i]) {
            record_loss(ar_in_.cargo[i].owner, ar_cargo_[i]);
            battle_loss(ar_cargo_[i], planet, ar_in_.from_tactical);  // mcx4 t05
        }
    // AI_GALACTIC_TOKENS §9.4: a land auto-resolve keeps only the winner's persisted built objects (0x60b930; on an attacker
    // win 0x2b76a0 site B filters again by the attacker, the same result). [port] no winner: the records stay.
    if (!space && r.valid && r.winner != kNoPlayer) sim_->keep_built_objects(planet, r.winner);
    if (r.valid && r.winner != kNoPlayer && r.loser != kNoPlayer) {
        if (r.retreating != kNoPlayer) {
            if (!space && r.retreating == head.defender) retreat_ground(r.retreating, planet, surface_units(planet, r.retreating));
            else retreat_fleets(r.retreating, planet);
        }
        if (r.winner == head.attacker) {
            sim_->clear_queue(planet, space ? kSpaceQueue : kGroundQueue);
            if (!space) land_survivors(head.attacker, planet, head.units);
        }
        post_results(head, r.winner, r.loser, r.retreating, kVictoryAllDestroyed);
        rewrite_defenders(r.loser, r.winner);
    }
    log_.push_back(std::move(e));
    release_pause();
    pop_head(head.kind);
}

// a2m r2: the galactic auto-resolve bounty (legacy docs/re/A2M_R2_RE_B.md §2 [H]; amounts traced in legacy docs/re/A2M_R2_UW_BOUNTY_TRACE.md §1).
// Every object the auto-resolve kills runs the death handler 0x39bdb0 -> 0x392600 with the other battle side as the killer
// K (0x60b930: the first combatant of the other side's list). Galactic branch, per dying object of owner O and type T:
// - gates: O != K and O not allied with K (an ownerless object passes); B = T's bounty (bounty.hpp) > 0;
// - case A, K's faction has Benefits_From_Corruption: paid when the planet the object dies at (its parent chain ends at
//   the battle planet) is corrupted with Racketeering (D +0x2f4 == 3);
// - case B, else when O's faction has Benefits_From_Corruption: paid when K owns a NalHutta / NalHutta_Story planet;
// - paid as Add_Credits(K, round(B), notify 0), one call per object (Credit_Multiplier applies inside add_credits).
// No Bounty_On_Faction ability, percentage or stacking in galactic. Objects: each dying combatant pays its own type's
// bounty, except a squadron / company holder [port: the traced battles pay 0 for every holder, while the port's typed
// view gives holders a CategoryMask], then each member of a holder (the linked objects die with it), then a carried company's
// Company_Transport_Unit (orbit cargo, or a land attacker coming down from orbit). The galactic starbase (a planet level,
// not an object) and the losing planet's ground structures (cleared through 0x4bb4a0 -> 0x391310, not the death handler)
// pay nothing; one the winner's roll killed pays like any other combatant (#2157). Order: combatant order, then cargo order [port: draw-free, tier 3].
void ConflictManager::pay_auto_resolve_bounty(const ConflictInfo& head, ConflictLogEntry& e) {
    const GalacticRules& gr = sim_->rules();
    const auto& players = sim_->players();
    if (head.attacker == head.defender) return;
    if (!sim_->story_gates().bounty_collection) return;  // DISABLE_BOUNTY_COLLECTION (STY1, STORY_REWARDS_GALACTIC §3.5)
    const auto valid = [&](int32_t p) { return p >= 0 && static_cast<size_t>(p) < players.size(); };
    const auto benefits = [&](int32_t p) {
        if (!valid(p)) return false;
        const uint32_t f = players[static_cast<size_t>(p)].faction;
        return f < gr.factions.size() && gr.factions[f].benefits_from_corruption;
    };
    const bool racketeering = sim_->planets()[head.planet].corruption == kCorruptionRacketeering;
    const auto owns_nalhutta = [&](int32_t k) {
        for (const PlanetState& p : sim_->planets())
            if (p.is_planet && p.owner == k &&
                std::find(rules_->nalhutta_types.begin(), rules_->nalhutta_types.end(), p.type) != rules_->nalhutta_types.end())
                return true;
        return false;
    };
    const auto pay = [&](uint32_t t, int32_t owner, int32_t killer) {
        if (!valid(killer) || owner == killer || (owner != kNoPlayer && sim_->allied(owner, killer))) return;
        const int32_t n = rules_->type(t).bounty;  // already rounded (type_bounty)
        if (n <= 0) return;
        if (benefits(killer)) {
            if (!racketeering) return;
        } else if (!benefits(owner) || !owns_nalhutta(killer)) {
            return;
        }
        sim_->add_credits(killer, static_cast<float>(n), false);
        (killer == head.attacker ? e.attacker_bounty : e.defender_bounty) += n;  // #1150: the dialog's salvage
    };
    const auto object_dies = [&](ObjectHandle h, int32_t owner, bool carried) {
        if (!sim_->store().exists(h)) return;
        const int32_t killer = owner == head.attacker ? head.defender : head.attacker;
        const uint32_t t = static_cast<uint32_t>(sim_->store().type(h));
        const ConflictTypeInfo& ct = rules_->type(t);
        if (ct.members.empty()) pay(t, owner, killer);  // [port] a holder pays nothing itself (the traces: 0)
        for (const auto& [mt, n] : ct.members)
            for (int32_t k = 0; k < n; ++k) pay(mt, owner, killer);
        if (carried && t < gr.types.size() && gr.types[t].company_transport != kNoIndex)
            pay(gr.types[t].company_transport, owner, killer);
    };
    const AutoResolveResult& r = last_ar_;
    const bool space = head.kind == ConflictKind::Space;
    const std::vector<ObjectHandle>& structures = sim_->planets()[head.planet].structures;
    for (size_t i = 0; i < ar_objects_.size() && i < r.survives.size(); ++i) {
        if (r.survives[i]) continue;
        const ArCombatant& c = ar_in_.combatants[i];
        if (!c.starbase.empty() || c.planet) continue;  // the starbase level / the land planet (#558): no object dies
        // [port] #2157: the loser's ground structures all count as cleared with the planet; retail pays for one its roll killed
        // before the planet's turn came (tier 2: credits only). The winner's die like any other combatant.
        if (!space && c.owner == r.loser && std::find(structures.begin(), structures.end(), ar_objects_[i]) != structures.end()) continue;
        // Land: the attacker's units are the companies coming down from orbit (auto_setup).
        object_dies(ar_objects_[i], c.owner, !space && c.owner == head.attacker);
    }
    for (size_t i = 0; i < ar_cargo_.size() && i < r.cargo_survives.size(); ++i)
        if (!r.cargo_survives[i]) object_dies(ar_cargo_[i], ar_in_.cargo[i].owner, true);
}

}  // namespace alamo::galactic
