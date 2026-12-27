#include "alamo/galactic/conflicts.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

#include "alamo/galactic/bounty.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/crc_table_order.hpp"
#include "alamo/core/hash.hpp"

namespace alamo::galactic {

// ---- tactical battle ----

void ConflictManager::split_space_forces(int32_t player, const std::vector<ObjectHandle>& all, BattleForces& out) const {
    out.player = player;
    out.start.clear();
    out.reserve.clear();
    const auto& store = sim_->store();
    const uint32_t f = player >= 0 && static_cast<size_t>(player) < sim_->players().size() ? sim_->players()[static_cast<size_t>(player)].faction : kNoIndex;
    float cap = rules_->faction(f).space_unit_cap;
    // #2147 (0x2bd500 [H]): the transports start first, up to the cap in a count of their own; they take nothing from the ships' share.
    std::vector<ObjectHandle> units;
    for (ObjectHandle h : all)
        if (!flies_as_transport(h)) units.push_back(h);
        else (static_cast<float>(out.start.size()) < cap ? out.start : out.reserve).push_back(h);
    enum class Slot : uint8_t { Reserve, Fixed, Plain };
    std::vector<Slot> slots(units.size(), Slot::Reserve);
    // Containers (squadron / company holders) take one cap slot each, list order [M: slot = 1].
    std::vector<uint32_t> plain;
    for (uint32_t i = 0; i < units.size(); ++i) {
        const uint32_t t = static_cast<uint32_t>(store.type(units[i]));
        if (rules_->type(t).super_weapon) {  // rule 1 [port: outside the cap split, no cap used]
            slots[i] = Slot::Fixed;
            continue;
        }
        if (!rules_->type(t).members.empty()) {
            if (cap >= 1.0f) {
                slots[i] = Slot::Fixed;
                cap -= 1.0f;
            }
        } else {
            plain.push_back(i);
        }
    }
    struct Group {
        uint32_t type;
        int32_t pop;
        std::vector<uint32_t> idx;
        size_t left;  // untaken = idx[0, left)
    };
    std::vector<Group> groups;
    for (uint32_t i : plain) {
        const uint32_t t = static_cast<uint32_t>(store.type(units[i]));
        Group* g = nullptr;
        for (Group& x : groups)
            if (x.type == t) g = &x;
        if (!g) {
            const ConflictTypeInfo& ti = rules_->type(t);
            groups.push_back({t, ti.space_population_override >= 0 ? ti.space_population_override : ti.population, {}, 0});
            g = &groups.back();
        }
        g->idx.push_back(i);
        g->left = g->idx.size();
    }
    // The type table walk determines which groups get the last cap slots.
    // #1778: at Kuat a carrier precedes the Imperial I even though it appears later in orbit.
    const auto& types = sim_->rules().types;
    std::vector<uint32_t> keys;
    for (const Group& g : groups) {
        if (g.type >= types.size() || types[g.type].name.empty()) break;
        keys.push_back(name_crc(types[g.type].name));
    }
    const auto order = crc_table_order(keys);
    // Retain input order if missing names or CRC collisions would drop a distinct type.
    if (order.size() == groups.size()) {
        std::vector<Group> ordered;
        ordered.reserve(groups.size());
        for (uint32_t i : order) ordered.push_back(std::move(groups[i]));
        groups.swap(ordered);
    }
    // #1778: plain ships enter the tactical grid in pick order across all three passes.
    std::vector<uint32_t> picks;
    auto take = [&](Group& g) {
        const uint32_t i = g.idx[--g.left];
        slots[i] = Slot::Plain;
        picks.push_back(i);
    };
    // Pass A.
    for (Group& g : groups) {
        if (g.pop < 1) {
            while (g.left > 0) take(g);
        } else if (static_cast<float>(g.pop) <= cap) {
            take(g);
            cap -= static_cast<float>(g.pop);
        }
    }
    // Pass B.
    size_t n = 0;
    for (const Group& g : groups) n += g.left;
    if (n > 0) {
        int32_t used = 0;
        for (Group& g : groups) {
            if (g.left == 0) continue;
            const float share = static_cast<float>(g.left) / static_cast<float>(n) * cap + 0.5f;
            int32_t k = static_cast<int32_t>(std::floor(share)) / g.pop;
            k = std::min(k, static_cast<int32_t>(g.left));
            for (int32_t j = 0; j < k; ++j) take(g);
            used += k * g.pop;
        }
        cap -= static_cast<float>(used);
    }
    // Pass C.
    for (Group& g : groups)
        while (g.left > 0 && static_cast<float>(g.pop) <= cap) {
            take(g);
            cap -= static_cast<float>(g.pop);
        }
    size_t next = 0;
    for (uint32_t i = 0; i < units.size(); ++i) {
        if (slots[i] == Slot::Reserve) out.reserve.push_back(units[i]);
        else out.start.push_back(units[slots[i] == Slot::Fixed ? i : picks[next++]]);
    }
}

// 0x2bd500 rules 2 / 3 (BT §2.3). [port] a forced type / flagship with no matching unit falls through to the next
// rule. Rule 1 holds in every branch: a TACTICAL_SUPER_WEAPON unit always goes to the start force.
void ConflictManager::split_space_forces(int32_t player, const std::vector<ObjectHandle>& units, BattleForces& out, uint32_t forced_type,
                                         bool flagship, const std::vector<ObjectHandle>& leads) const {
    size_t pick = units.size();
    if (forced_type != kNoIndex)
        for (size_t i = 0; i < units.size() && pick == units.size(); ++i)
            if (static_cast<uint32_t>(sim_->store().type(units[i])) == forced_type) pick = i;
    if (pick == units.size() && flagship)
        for (size_t i = 0; i < units.size() && pick == units.size(); ++i)
            if (std::find(leads.begin(), leads.end(), units[i]) != leads.end()) pick = i;
    if (pick == units.size()) {
        split_space_forces(player, units, out);
        return;
    }
    out.player = player;
    out.start.clear();
    out.reserve.clear();
    for (size_t i = 0; i < units.size(); ++i)
        (i == pick || rules_->type(static_cast<uint32_t>(sim_->store().type(units[i]))).super_weapon ? out.start : out.reserve)
            .push_back(units[i]);
}

// OI galactic: Raid_Force_* test 0x432e20 (TACTICAL_GAPS 4.2), the battle host's reading: required faction, every
// member free or limited (free mask tested first [M]), 1 <= limited <= max, heroes <= max.
bool ConflictManager::raid_force(int32_t player, const std::vector<ObjectHandle>& units) const {
    if (rules_->raid_limited_mask == 0 && rules_->raid_free_mask == 0) return false;  // TR: never a raid
    if (!rules_->raid_required_faction.empty()) {
        if (player < 0 || static_cast<size_t>(player) >= sim_->players().size()) return false;
        const uint32_t f = sim_->players()[static_cast<size_t>(player)].faction;
        if (f >= sim_->rules().factions.size() || !ascii_iequals(sim_->rules().factions[f].name, rules_->raid_required_faction)) return false;
    }
    int32_t limited = 0, heroes = 0;
    for (ObjectHandle h : units) {
        const ConflictTypeInfo& ti = rules_->type(static_cast<uint32_t>(sim_->store().type(h)));
        if (ti.hero) ++heroes;
        if ((ti.categories & rules_->raid_free_mask) != 0) continue;
        if ((ti.categories & rules_->raid_limited_mask) != 0) ++limited;
        else return false;
    }
    return limited >= 1 && limited <= rules_->raid_max_limited && heroes <= rules_->raid_max_heroes;
}

void ConflictManager::split_land_forces(const ConflictInfo& head, BattleForces& d, BattleForces& a) const {
    split_land_impl(head, d, a, kNoIndex, false);
}

void ConflictManager::split_land_forces(const ConflictInfo& head, BattleForces& d, BattleForces& a, uint32_t forced_type) const {
    split_land_impl(head, d, a, forced_type, true);
}

// linked (a sandbox LINK_TACTICAL record): [port] record units the attacker already landed (a link fired by
// STORY_LAND_ON / DEPLOY: the original's last-invade vector holds the just-landed units) count like record units in orbit.
void ConflictManager::split_land_impl(const ConflictInfo& head, BattleForces& d, BattleForces& a, uint32_t forced_type, bool linked) const {
    d.player = head.defender;
    d.start = surface_units(head.planet, head.defender);  // every surface object starts, no cap
    d.reserve.clear();
    a.player = head.attacker;
    a.start.clear();
    a.reserve.clear();
    const std::vector<ObjectHandle> cargo = orbit_cargo(head.planet, head.attacker);
    std::vector<ObjectHandle> rec;  // the record's units that are still in orbit, record order
    const std::vector<ObjectHandle> landed = linked ? surface_units(head.planet, head.attacker) : std::vector<ObjectHandle>{};
    for (ObjectHandle h : head.units)
        if (std::find(cargo.begin(), cargo.end(), h) != cargo.end() || std::find(landed.begin(), landed.end(), h) != landed.end())
            rec.push_back(h);
    if (rec.empty()) return;
    if (raid_force(head.attacker, rec)) {
        a.start = rec;
        return;
    }
    const auto& gt = sim_->rules().types;
    const auto hero = [&](ObjectHandle h) { return rules_->type(static_cast<uint32_t>(sim_->store().type(h))).hero; };
    const auto name = [&](ObjectHandle h) {
        const uint32_t t = static_cast<uint32_t>(sim_->store().type(h));
        return t < gt.size() ? std::string_view(gt[t].name) : std::string_view();
    };
    ObjectHandle lead;
    // rule (a) (0x29c0c0): the first record unit that is a fleet lead (UI record +0x32, #515) or of the forced type.
    for (ObjectHandle h : rec)
        if (sim_->pathfinder(h) || (forced_type != kNoIndex && static_cast<uint32_t>(sim_->store().type(h)) == forced_type)) {
            lead = h;
            break;
        }
    for (const std::string& want : rules_->preferred_pathfinder_types) {
        if (lead) break;
        for (int pass = 0; pass < 2 && !lead; ++pass)
            for (ObjectHandle h : rec)
                if (hero(h) == (pass == 1) && ascii_iequals(name(h), want)) {
                    lead = h;
                    break;
                }
        if (lead) break;
    }
    for (int pass = 0; pass < 2 && !lead; ++pass)
        for (ObjectHandle h : rec)
            if (hero(h) == (pass == 1)) {
                lead = h;
                break;
            }
    a.start.push_back(lead);
    for (ObjectHandle h : rec)  // the other record units first (record order), then the other transports in orbit
        if (h != lead) a.reserve.push_back(h);
    for (ObjectHandle h : cargo)
        if (std::find(rec.begin(), rec.end(), h) == rec.end()) a.reserve.push_back(h);
}

std::string ConflictManager::choose_map(const ConflictInfo& head, int32_t base_level, bool* ok) {
    *ok = true;
    const bool space = head.kind == ConflictKind::Space;
    const PlanetState& p = sim_->planets()[head.planet];
    std::string name;
    const ConflictTypeInfo& pt = rules_->type(p.type);
    const std::string& field = space ? pt.space_map : pt.land_map;
    if (!field.empty()) {
        name = field;
    } else {
        // BT §2.1 step 1.2 (CU8F_T03_T05_RE §1.3 / §1.4): the picker runs every time the planet type names no
        // map; the stored pick (planet data +0x1e0) is only its preferred name (the scan stops after it), and the answer is
        // stored back every time, an empty one included (a miss clears the earlier pick).
        if (pt.terrain < 0) {
            *ok = false;  // unknown Terrain: the start fails
            return {};
        }
        const uint32_t f = head.defender >= 0 && static_cast<size_t>(head.defender) < sim_->players().size()
                               ? sim_->players()[static_cast<size_t>(head.defender)].faction
                               : kNoIndex;
        const int32_t faction = head.defender == -1 ? -1 : rules_->faction(f).map_faction;  // -1 only for defender id -1
        const std::string preferred = head.planet < planet_map_.size() ? planet_map_[head.planet] : std::string();
        if (pick_map) name = pick_map(space, pt.terrain, faction, base_level, preferred);
        if (head.planet < planet_map_.size()) planet_map_[head.planet] = name;
    }
    if (!head.map.empty()) name = head.map;
    if (name.empty()) name = space ? "_Space_Temperate1.ted" : "_Desert_L5_01.ted";
    return name;
}

bool ConflictManager::start_linked(LinkedBattle b) {
    if (state_ != ConflictState::Idle) return false;
    const bool space = b.kind == ConflictKind::Space;
    const bool queued = space ? initiate_space_conflict(b.planet, b.attacker, b.defender, std::move(b.map), true)
                              : land_invade(b.planet, std::move(b.units), b.attacker, b.defender, std::move(b.map), true);
    if (!queued) return false;
    active_ = b.kind;
    if (begin_battle(queue(b.kind).front(), b.sandbox ? Linked::Sandbox : Linked::Plain, b.forced_type, b.flagship_split)) {
        state_ = ConflictState::InBattle;
        return true;
    }
    drop_head(b.kind, true);
    return false;
}

bool ConflictManager::begin_battle(const ConflictInfo& head, Linked linked, uint32_t forced_type, bool flagship) {
    BattleRequest req;
    req.info = head;
    req.linked = linked != Linked::No;
    req.sandbox = linked == Linked::Sandbox;  // q6: the GOM+0x618 == 9 battle (§9.4 gate)
    const bool space = head.kind == ConflictKind::Space;
    const PlanetState& p = sim_->planets()[head.planet];
    const auto& store = sim_->store();
    if (space) {
        req.base_level = p.starbase_level;
        if (store.alive(p.starbase) && (p.starbase_owner == head.defender || p.starbase_owner == head.attacker))
            req.starbase = p.starbase;
    } else {
        req.base_level = sim_->ground_base_level(head.planet);
    }
    // #1777: space uses the planet's orbital list even when a visiting fleet supplies the defender.
    // Land uses the defender's ground buildings: an orbital one would take a base marker from them (#1819).
    for (ObjectHandle s : p.structures) {
        if (space ? store.alive(s) && is_orbital_structure_type(sim_->rules().types[store.type(s)])
                  : sim_->is_live_ground_structure(s) && store.owner(s) == head.defender)
            req.structures.push_back(s);
    }
    bool ok = true;
    req.map = choose_map(head, req.base_level, &ok);
    if (!ok) return false;
    if (linked == Linked::Plain) {
        // storyb t15 (BT §2.9.3 step 5-6 / §2.9.5 [H]): a non-sandbox linked battle clears the planet snapshot (+0x518, the
        // base fields) with both force maps, so no galactic structure or starbase enters and the base level is 0: every
        // map object comes from the .ted (objects above base level 0 are dropped) and the mission's plots.
        req.structures.clear();
        req.starbase = ObjectHandle{};
        req.base_level = 0;
    }
    if (linked == Linked::Plain) {  // BT §2.9.5: both force maps cleared, no galactic unit enters the battle
        for (int32_t pl : {head.defender, head.attacker}) {
            BattleForces f;
            f.player = pl;
            req.forces.push_back(std::move(f));
        }
    } else if (space) {
        for (int32_t pl : {head.defender, head.attacker}) {
            BattleForces f;
            if (linked == Linked::Sandbox && !human(pl)) {
                f.player = pl;  // §2.9.5 sandbox: AI sides get nothing
            } else if (linked == Linked::Sandbox) {  // 0x2bce30 with Param6 / Param14
                const std::vector<ObjectHandle> units = space_battle_units(head.planet, pl);
                std::vector<ObjectHandle> leads;  // rule 3: the fleet-lead units (UI record +0x32, #515; legacy docs/re/UI.md §7.4)
                for (ObjectHandle m : orbit_units(head.planet, pl))  // [port] a company's mark is for the landing, not its transport
                    if (sim_->pathfinder(m)) leads.push_back(m);
                split_space_forces(pl, units, f, forced_type, flagship, leads);
            } else if (pl == head.attacker && human(pl)) {
                // [port: Gabriel 2026-11-30] a human attacker's fleet lead (#515) jumps in alone and the rest of its forces wait
                // in the reserve for the player to bring in, as rule 3 (flagship split) does for a sandbox battle; with no
                // lead set, the cap split. The defender's orbit forces are already there and an AI side places no
                // reinforcements, so they keep the cap split.
                const std::vector<ObjectHandle> units = space_battle_units(head.planet, pl);
                std::vector<ObjectHandle> leads;
                for (ObjectHandle m : orbit_units(head.planet, pl))
                    if (sim_->pathfinder(m)) leads.push_back(m);
                split_space_forces(pl, units, f, kNoIndex, true, leads);
            } else {
                split_space_forces(pl, space_battle_units(head.planet, pl), f);
            }
            if (cfg_.attach_to_flagship) add_flagship_contents(head.planet, f);  // #754
            req.forces.push_back(std::move(f));
        }
    } else {  // OI galactic: TACTICAL_GAPS 4.2 land split (sandbox, BT §2.9.5: humanOnly = 1)
        BattleForces d, a;
        if (linked == Linked::Sandbox) split_land_forces(head, d, a, forced_type);  // Param6 lead rule (a)
        else split_land_forces(head, d, a);
        for (BattleForces* f : {&d, &a})
            if (linked == Linked::Sandbox && !human(f->player)) {
                f->start.clear();
                f->reserve.clear();
            }
        req.forces.push_back(std::move(d));
        req.forces.push_back(std::move(a));
    }
    req.land_base_destruction_forces_retreat = rules_->land_base_destruction_forces_retreat;
    req.space_station_destruction_forces_retreat = rules_->space_station_destruction_forces_retreat;
    request_ = std::move(req);
    return start_battle && start_battle(request_);
}

bool ConflictManager::story_locked(const ConflictInfo& c) const {
    return story_lock ? story_lock(c) : sim_->campaign_autoresolve_disabled();
}

bool ConflictManager::autoresolve_locked(const ConflictInfo& c) const {
    if (rules_->always_bypass_autoresolve || story_locked(c)) return true;
    if (sim_->autoresolve_excluded(c.planet, c.kind == ConflictKind::Land)) return true;
    return sim_->story_campaign() && c.kind == ConflictKind::Space && story_autoresolve_unit(c);
}

bool ConflictManager::story_autoresolve_unit(const ConflictInfo& c) const {
    if (c.planet >= sim_->planets().size()) return false;
    const auto& store = sim_->store();
    const auto flagged = [this](uint32_t t) {
        if (rules_->type(t).prevents_story_autoresolve) return true;
        for (const auto& [mt, n] : rules_->type(t).members)
            if (rules_->type(mt).prevents_story_autoresolve) return true;
        return false;
    };
    for (uint32_t fi : sim_->planets()[c.planet].orbit) {
        const FleetState& f = sim_->fleets()[fi];
        if (!f.alive || f.moving || (f.owner != c.attacker && f.owner != c.defender)) continue;
        if (f.story_autoresolve_lock) return true;  // a fleet that once held such a unit (+0x95)
        for (ObjectHandle m : f.contents)
            if (store.alive(m) && flagged(static_cast<uint32_t>(store.type(m)))) return true;
    }
    return false;
}

void ConflictManager::finish_battle(const BattleResult& result, LinkedResolution resolution) {
    if (state_ != ConflictState::InBattle || queue(active_).empty()) return;
    const ConflictInfo head = queue(active_).front();
    const bool space = head.kind == ConflictKind::Space;
    const PlanetIndex planet = head.planet;
    const int32_t A = head.attacker, D = head.defender;
    const int32_t W = result.winner;
    // mcx4 t07 (Q7.4, 0x448cb0 from the won-battle story events 0x32f4d0 / 0x32f570): the local player won this fought
    // battle, so its Autoresolve_Exclusion_Locations pair is done.
    if (W != kNoPlayer && W == sim_->local_player()) sim_->autoresolve_exclusion_won(planet, !space);
    const int32_t L = W == D ? A : D;
    const auto& store = sim_->store();
    ConflictLogEntry e = log_entry(head, 2);
    e.winner = W;
    e.loser = L;
    e.map = request_.map;
    auto player_of = [this](int32_t p) -> const FactionRules* {
        if (p < 0 || static_cast<size_t>(p) >= sim_->players().size()) return nullptr;
        const uint32_t f = sim_->players()[static_cast<size_t>(p)].faction;
        return f < sim_->rules().factions.size() ? &sim_->rules().factions[f] : nullptr;
    };
    // Objects killed in the battle. mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §13): each hero lost in the battle goes through
    // "hero defeated" (respawn at the conflict planet, default time) before it is removed.
    for (ObjectHandle h : result.destroyed) {
        if (!store.alive(h)) continue;
        (store.owner(h) == A ? e.attacker_losses : e.defender_losses)++;
        if (h == sim_->planets()[planet].starbase) {
            sim_->replace_starbase(planet, kNoIndex);
        } else {
            battle_loss(h, planet, true);
        }
    }
    // mcx4 t22 (MCX4_RE_ANSWERS_TACTICAL §13): a surviving company loses its dead members (GalacticSim::lose_company_members).
    for (const auto& [h, members] : result.survivors) sim_->lose_company_members(h, members, planet);
    if (result.starbase_destroyed && store.alive(sim_->planets()[planet].starbase)) {
        (sim_->planets()[planet].starbase_owner == A ? e.attacker_losses : e.defender_losses)++;
        sim_->replace_starbase(planet, kNoIndex);
    }
    // §3.1 step 2: a non-playable loser is wiped from the galaxy.
    const FactionRules* lf = player_of(L);
    if (lf && !lf->is_playable) wipe_player(L);
    // Step 3: retreat player.
    int32_t R = result.retreated;
    if (result.victory == kVictoryEnemyBaseDestroyed) {
        R = D;
    } else if (result.victory == kVictoryStory) {
        R = L;
    } else if (result.victory == kVictoryStarbaseDestroyed) {
        const FactionRules* df = player_of(D);
        if (df && !df->is_playable && !df->is_neutral) {
            wipe_player(D);
            R = kNoPlayer;
        } else {
            R = D;
        }
    }
    // OI galactic (TACTICAL_GAPS 4.8 step 4): a super weapon the winner cannot kill makes the winner retreat.
    if (sim_->super_weapon_forces_retreat(planet, W)) R = W;
    e.retreating = R;
    // story t07 (BT §2.9.6): a linked battle with a resolution won by a human skips the retreat of R (space: only the
    // defender side's fleet retreat) and applies the resolution after the landing.
    const bool resolve = resolution != LinkedResolution::None && human(W);
    // §3.2 planet write-back.
    const PlanetState& p = sim_->planets()[planet];
    if (!space && W == A) {
        if (p.starbase_level > 0 && p.starbase_owner != W && store.alive(p.starbase)) sim_->replace_starbase(planet, kNoIndex);
        sim_->reevaluate_queue(planet, kGroundQueue, sim_->ground_base_level(planet));
        sim_->reevaluate_queue(planet, kSpaceQueue, sim_->planets()[planet].starbase_level);
    }
    if (!space) sim_->keep_built_objects(planet, W);  // always (land): only the winner's persisted built objects stay (§9.4)
    if (W == A) sim_->clear_queue(planet, space ? kSpaceQueue : kGroundQueue);
    // §3.3 fleets / ground.
    if (!space) {
        // 0x28bf10 [H]: after a land battle only the troops on the ground leave; the fleets above stay. Retail holds the landed
        // companies in the planet's surface list; the port leaves them in their fleets, so the battle names them.
        if (R != kNoPlayer && !resolve) retreat_ground(R, planet, R == A ? result.landed : surface_units(planet, R));
        if (W == A) land_survivors(A, planet, head.units);
    } else {
        for (int32_t side : {D, A}) {
            if ((R == kNoPlayer && side != W) || (R != kNoPlayer && side == R)) {
                if (resolve && side == D) continue;
                retreat_fleets(side, planet);
                const PlanetState& pp = sim_->planets()[planet];
                if (pp.starbase_owner == side && store.alive(pp.starbase)) sim_->replace_starbase(planet, kNoIndex);
            }
        }
    }
    if (resolve) apply_resolution(head, resolution);
    post_results(head, W, L, R, result.victory);
    rewrite_defenders(L, W);
    log_.push_back(std::move(e));
    pop_head(head.kind);
}

// the post-battle resolution of a linked battle (0x2a7580 -> land 0x2aa510 / space 0x2aa8e0, BT §2.9.6).
// [M] for the base steps: "cut to level 0" = the owner's ground structures destroyed (the port's ground base level is
// the structure count) / the starbase removed; 0x27f370's per-type player call is not modelled [port].
void ConflictManager::apply_resolution(const ConflictInfo& head, LinkedResolution resolution) {
    const bool space = head.kind == ConflictKind::Space;
    const PlanetIndex planet = head.planet;
    const auto& store = sim_->store();
    const bool want_human = resolution == LinkedResolution::RetreatPlayer;
    if (resolution == LinkedResolution::DestroyAi) {
        if (space) {
            std::vector<ObjectHandle> fleets;  // AI fleets in orbit (orbit order), members released with the fleet
            for (uint32_t fi : sim_->planets()[planet].orbit) {
                const FleetState& f = sim_->fleets()[fi];
                if (f.alive && !f.moving && f.owner != kNoPlayer && !human(f.owner)) fleets.push_back(f.object);
            }
            for (ObjectHandle f : fleets) {
                // mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §13: 0x2aa8e0 -> fleet / transport destroy -> 0x3a01f0 per hero)
                const uint32_t fi = sim_->fleet_of(f);
                if (fi != kNoFleet)
                    for (ObjectHandle m : std::vector<ObjectHandle>(sim_->fleets()[fi].contents)) sim_->hero_defeated(m, planet);
                sim_->destroy_object(f);
            }
        } else {
            std::vector<ObjectHandle> kill;  // every AI-owned surface unit (surface order)
            for (ObjectHandle u : sim_->planets()[planet].surface)
                if (store.alive(u) && store.owner(u) != kNoPlayer && !human(store.owner(u))) kill.push_back(u);
            for (ObjectHandle u : kill) battle_loss(u, planet, true);  // mcx4 t05 (§13: 0x2aa510 -> 0x3a01f0 per hero)
        }
    } else {
        for (int32_t side : {head.attacker, head.defender}) {
            if (side == kNoPlayer || human(side) != want_human) continue;
            if (space) retreat_fleets(side, planet);
            else retreat_ground(side, planet, surface_units(planet, side));
        }
    }
    // The base step: RetreatPlayer cuts a human-owned base, RetreatAi / DestroyAi an AI-owned one.
    const PlanetState& p = sim_->planets()[planet];
    if (space) {
        if (p.starbase_level > 0 && store.alive(p.starbase) && p.starbase_owner != kNoPlayer && human(p.starbase_owner) == want_human)
            sim_->replace_starbase(planet, kNoIndex);
    } else {
        std::vector<ObjectHandle> cut;
        for (ObjectHandle st : p.structures)
            if (sim_->is_live_ground_structure(st) && store.owner(st) != kNoPlayer && human(store.owner(st)) == want_human) cut.push_back(st);
        for (ObjectHandle st : cut) sim_->destroy_object(st);
    }
}

// OI galactic: corruption-mission battle end (TACTICAL_GAPS 4.8, 0x28bf10).
void ConflictManager::finish_corruption_mission(const BattleResult& result) {
    if (state_ != ConflictState::InBattle || queue(active_).empty()) return;
    const ConflictInfo head = queue(active_).front();
    const auto& store = sim_->store();
    ConflictLogEntry e = log_entry(head, 2);
    e.winner = result.winner;
    e.loser = result.winner == head.defender ? head.attacker : head.defender;
    e.map = request_.map;
    for (ObjectHandle h : result.destroyed) {  // [M] the battle's deaths still reach the galaxy
        if (!store.alive(h)) continue;
        (store.owner(h) == head.attacker ? e.attacker_losses : e.defender_losses)++;
        if (h == sim_->planets()[head.planet].starbase) {
            sim_->replace_starbase(head.planet, kNoIndex);
        } else {
            battle_loss(h, head.planet, true);  // mcx4 t05
        }
    }
    for (const auto& [h, members] : result.survivors) sim_->lose_company_members(h, members, head.planet);  // mcx4 t22
    log_.push_back(std::move(e));
    pop_head(head.kind);
}

// --- P4 sim (owner: galactic agent): Set_Retreating and the tactical auto-resolve (conflicts.hpp) ---
bool ConflictManager::set_retreating(int32_t player) {
    if (queue(active_).empty() || player == kNoPlayer) return false;
    const ConflictInfo& head = queue(active_).front();
    // [port] a player outside the two sides is refused (vf9's early withdrawal only acts for a side, BT §4.6 [M]).
    if (player != head.attacker && player != head.defender) return false;
    // 0x80670003 before Begin, 0x8067000A when a retreat is already set (P4_SIM_SYSTEMS §9.2) [H].
    if (state_ != ConflictState::AutoRunning || retreating_ != kNoPlayer) return false;
    retreating_ = player;
    return true;
}

int32_t ConflictManager::resolve_battle(const BattleResult& so_far, const ReportLoss& report_loss) {
    if (state_ != ConflictState::InBattle || queue(active_).empty()) return kNoPlayer;
    const ConflictInfo head = queue(active_).front();
    const auto& store = sim_->store();
    for (ObjectHandle h : so_far.destroyed) {  // the battle's deaths so far
        if (!store.alive(h)) continue;
        if (h == sim_->planets()[head.planet].starbase) {
            sim_->replace_starbase(head.planet, kNoIndex);
        } else {
            battle_loss(h, head.planet, true);  // mcx4 t05
        }
    }
    if (so_far.starbase_destroyed && store.alive(sim_->planets()[head.planet].starbase)) sim_->replace_starbase(head.planet, kNoIndex);
    for (const auto& [h, members] : so_far.survivors) sim_->lose_company_members(h, members, head.planet);  // mcx4 t22
    auto_setup(head, true);
    force_ = true;
    ar_in_.retreating = retreating_;
    last_ar_ = auto_resolve(ar_in_, rules_->contrast, rules_->auto_resolve, *rng_);
    const int32_t winner = last_ar_.valid ? last_ar_.winner : head.defender;  // [port] no two sides: the defender holds
    auto_finish(head, report_loss);
    return winner;
}
// --- end P4 sim ---

}  // namespace alamo::galactic
