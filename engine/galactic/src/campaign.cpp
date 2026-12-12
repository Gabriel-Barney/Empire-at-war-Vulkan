#include "alamo/galactic/campaign.hpp"
#include "alamo/core/sim_crc.hpp"
#include "galactic_records.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <span>
#include <utility>

#include "alamo/objects/behaviors.hpp"

namespace alamo::galactic {

using objects::SpawnParams;
namespace beh = objects::beh;

namespace {

void note(std::vector<std::string>* diag, std::string msg) {
    if (diag) diag->push_back(std::move(msg));
}

template <class T>
void erase_value(std::vector<T>& v, const T& x) {
    v.erase(std::remove(v.begin(), v.end(), x), v.end());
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
    int32_t n = 0;
    if (orbital ? p.starbase_level > 0 : ground_base_level(planet) > 0)
        for (ObjectHandle s : p.structures)
            if (store_->alive(s)) {
                const TypeInfo& st = rules_->types[static_cast<size_t>(store_->type(s))];
                n += (orbital ? is_orbital_structure_type(st) : is_ground_structure_type(st)) ? 1 : 0;
            }
    for (const auto& q : p.queue)
        for (const BuildEntry& e : q)
            n += (orbital ? is_orbital_structure_type(rules_->types[e.type]) : is_ground_structure_type(rules_->types[e.type])) ? 1 : 0;
    return n;
}

int32_t GalacticSim::ground_base_level(PlanetIndex planet) const {
    // Ground base level (planet data +0x130) is not kept as its own counter: it is the recount 0x4bdaa0 (A2M_R2_RE_A §1.1-1.2
    // [H], a2m r2), the number of live, finished ground structures (DUMMY_GROUND_STRUCTURE 0x5F, is_ground_structure_type)
    // in the planet's ground-structure list, each counting 1, clamped to 5. Queued structures and orbital structures never
    // count. The original recounts on every add / remove; counting on read gives the same value.
    int32_t n = 0;
    for (ObjectHandle s : planets_[planet].structures)
        if (store_->alive(s) && is_ground_structure_type(rules_->types[static_cast<size_t>(store_->type(s))])) ++n;
    return std::min(n, 5);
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
        v.hidden.set(i, p.hidden);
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
    // S10: planets in the conflict list (only set while conflicts are attached; empty => none).
    for (size_t i = 0; i < n; ++i)
        if (planets_[i].in_battle) {
            if (v.in_battle.empty()) v.in_battle.resize(n);
            v.in_battle.set(i);
        }
    return v;
}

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
    records_.pathfinders.clear();        // #515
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
    return true;
}

// ---- credits --------------------------------------------------------------------------------------------------

float GalacticSim::add_credits(int32_t player, float amount, bool notify_ai) {
    if (!valid_player(player)) return 0.0f;
    PlayerState& p = players_[static_cast<size_t>(player)];
    const float applied = econ::add_credits(p.account, amount, p.ai, credit_multiplier(player));
    if (notify_ai) notify_ai_credits(player, applied);  // GE 1.1 step 5 -> 0x4b0310 (A2K_T10_CREDIT_NOTIFY_RE)
    // q6 t21 (Q6_T15 "ELIM C") [H]: Add_Credits 0x27f370 tests Credits_Accrued for this player. [port] after the AI
    // notification (the order inside 0x27f370 is not recorded; the notification only reads).
    victory_test(player, VictoryCondition::CreditsAccrued);
    return applied;
}

void GalacticSim::recompute_credit_caps() {
    // 0x288f40 for every player in index order [H]. The "uncapped" game-mode test is [L]: assumed false.
    for (size_t i = 0; i < players_.size(); ++i) {
        econ::CreditAccount& a = players_[i].account;
        a.cap = econ::credit_cap(planets_owned(static_cast<int32_t>(i)), rules_->constants.credit_cap_per_planet);
        a.credits = std::min(a.credits, a.cap);
    }
}

// ---- income ---------------------------------------------------------------------------------------------------

int32_t GalacticSim::planet_base(const PlanetState& p) const {
    if (p.type >= rules_->types.size()) return 0;
    if (p.destroyed) return rules_->types[p.type].destroyed_credit_value;
    return p.base_value;
}

void GalacticSim::set_income_entry(PlanetState& p, uint8_t kind, float value) {
    for (IncomeEntry& e : p.income)
        if (e.kind == kind) {
            e.value = value;
            return;
        }
    IncomeEntry e;
    e.kind = kind;
    e.value = value;
    p.income.push_back(e);  // new entries go to the tail [H]
}

void GalacticSim::remove_income_entry(PlanetState& p, uint8_t kind) {
    p.income.erase(std::remove_if(p.income.begin(), p.income.end(), [kind](const IncomeEntry& e) { return e.kind == kind; }),
                   p.income.end());
}

float GalacticSim::planet_income(PlanetIndex planet, bool gross) {
    if (!valid_planet(planet)) return 0.0f;
    PlanetState& p = planets_[planet];
    const int32_t now = frame_;
    const EconomyConstants& c = rules_->constants;
    // 1. halted [H]
    if (now <= p.halt_until) return 0.0f;
    // 2. expire breakdown entries (expiry < now) [H]
    p.income.erase(std::remove_if(p.income.begin(), p.income.end(), [now](const IncomeEntry& e) { return e.expiry < now; }),
                   p.income.end());
    // 3. refresh the four standard entries [H]
    const int32_t b = planet_base(p);
    const TypeInfo& ti = rules_->types[p.type];
    set_income_entry(p, kIncomeBase, econ::income_base(b, p.black_market));
    bool keep = false;
    const ForceSide owner_side = valid_player(p.owner) ? faction_of(p.owner).force_alignment : ForceSide::Neutral;
    const float force = econ::income_force(b, owner_side, ti.the_force, ti.force_strength, c.credit_alignment_bonus,
                                           c.credit_alignment_penalty, &keep);
    if (keep) set_income_entry(p, kIncomeForce, force);
    else remove_income_entry(p, kIncomeForce);
    // Political: only when the owner is not the first Is_Neutral faction's player [H]. ASSUMPTION [L]: the
    // entry is removed when the value is 0 (GE: "some kinds remove their entry when the value is 0").
    const float political = p.owner != neutral_player_ ? econ::income_political(b, p.control, c.political_income_curve) : 0.0f;
    if (political != 0.0f) set_income_entry(p, kIncomePolitical, political);
    else remove_income_entry(p, kIncomePolitical);
    // Trade routes: links in link order; the neighbour must be held by the owner (or an ally: no alliance
    // model yet [M]) and the factor > 0 [H]. Removal at 0 [L] as above.
    float gain = 0.0f;
    for (uint32_t r : p.links) {
        const PlanetIndex nb = map_.routes.point_a[r] == planet ? map_.routes.point_b[r] : map_.routes.point_a[r];
        const float factor = map_.routes.credit_gain_factor[r];
        if (valid_planet(nb) && valid_player(p.owner) && planets_[nb].owner == p.owner && factor > 0.0f) gain += factor;
    }
    const float trade = econ::income_trade(b, gain);
    if (trade != 0.0f) set_income_entry(p, kIncomeTrade, trade);
    else remove_income_entry(p, kIncomeTrade);
    // 4. sum front to back [H]
    float sum = 0.0f;
    for (const IncomeEntry& e : p.income) sum += e.value;
    // 5./6. clamp, siphon [H]
    bool siphon = false;
    if (!gross && p.siphon_player != kNoPlayer) {
        if (p.corruption == kCorruptionNone && p.siphon_until < now) {  // siphon ended (0x3ff1f0)
            p.clear_siphon();  // 0x3ff1f0 clears the whole record
        } else {
            siphon = true;
        }
    }
    float siphoned = 0.0f;
    const float net = econ::income_finish(sum, p.min_income_set, p.min_income, p.max_income_set, p.max_income, siphon,
                                          p.siphon_fraction, &siphoned);
    if (siphon && p.siphon_fraction >= 0.0f && p.siphon_fraction <= 1.0f) p.siphon_amount = siphoned;
    return net;
}

float GalacticSim::planet_income_preview(PlanetIndex planet) const {
    float sum = 0.0f;
    if (!planet_income_preview_sum(planet, &sum)) return 0.0f;
    const PlanetState& p = planets_[planet];
    float siphoned = 0.0f;
    return econ::income_finish(sum, p.min_income_set, p.min_income, p.max_income_set, p.max_income, false, 0.0f, &siphoned);
}

float GalacticSim::planet_income_net_preview(PlanetIndex planet, float* siphoned) const {
    if (siphoned) *siphoned = 0.0f;
    float sum = 0.0f;
    if (!planet_income_preview_sum(planet, &sum)) return 0.0f;
    const PlanetState& p = planets_[planet];
    // planet_income's step 6: the siphon runs unless it has ended (0x3ff1f0's test) [H].
    const bool siphon = p.siphon_player != kNoPlayer && !(p.corruption == kCorruptionNone && p.siphon_until < frame_);
    float taken = 0.0f;
    const float net = econ::income_finish(sum, p.min_income_set, p.min_income, p.max_income_set, p.max_income, siphon,
                                          p.siphon_fraction, &taken);
    if (siphoned) *siphoned = taken;
    return net;
}

float GalacticSim::player_income_preview(int32_t player) const {
    // player_income(player, consume = false) without planet_income's list refresh / siphon writes [H order].
    if (!valid_player(player)) return 0.0f;
    const FactionRules& fr = faction_of(player);
    if (fr.is_neutral || !fr.can_control_planets || !fr.is_playable) return 0.0f;
    float s = 0.0f;
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        if (!planets_[i].is_planet) continue;
        if (planets_[i].owner == player) {
            s += planet_income_net_preview(i);
        } else if (planets_[i].corruption != kCorruptionNone && fr.benefits_from_corruption) {
            const float pct = econ::corruption_income_pct(rules_->constants, planets_[i].corruption);
            if (pct > 0.0f) {
                const float g = planet_income_preview(i) * pct;
                if (g > 0.0f) s += g;
            }
        }
        if (planets_[i].siphon_player == player) {
            float taken = 0.0f;
            planet_income_net_preview(i, &taken);
            s += taken;
        }
        if (fr.benefits_from_corruption && planets_[i].piracy_pool > 0.0f) s += planets_[i].piracy_pool;
    }
    return s;
}

bool GalacticSim::planet_income_preview_sum(PlanetIndex planet, float* out) const {
    // The summation order is part of the AI token values (and so of the AI / campaign CRCs): keep it.
    if (planet >= planets_.size()) return false;
    const PlanetState& p = planets_[planet];
    if (!p.is_planet || p.type >= rules_->types.size()) return false;
    if (frame_ <= p.halt_until) return false;
    const EconomyConstants& c = rules_->constants;
    const int32_t b = p.destroyed ? rules_->types[p.type].destroyed_credit_value : p.base_value;
    float sum = 0.0f;
    for (const IncomeEntry& e : p.income)
        if (e.kind == kIncomeAbility && e.expiry >= frame_) sum += e.value;
    sum += econ::income_base(b, p.black_market);
    bool keep = false;
    const ForceSide owner_side =
        valid_player(p.owner) && players_[static_cast<size_t>(p.owner)].faction < rules_->factions.size()
            ? rules_->factions[players_[static_cast<size_t>(p.owner)].faction].force_alignment
            : ForceSide::Neutral;
    const float force = econ::income_force(b, owner_side, rules_->types[p.type].the_force, rules_->types[p.type].force_strength,
                                           c.credit_alignment_bonus, c.credit_alignment_penalty, &keep);
    if (keep) sum += force;
    if (p.owner != neutral_player_) sum += econ::income_political(b, p.control, c.political_income_curve);
    float gain = 0.0f;
    for (const uint32_t rt : p.links) {
        const PlanetIndex nb = map_.routes.point_a[rt] == planet ? map_.routes.point_b[rt] : map_.routes.point_a[rt];
        const float factor = map_.routes.credit_gain_factor[rt];
        if (nb < planets_.size() && planets_[nb].is_planet && valid_player(p.owner) && planets_[nb].owner == p.owner && factor > 0.0f)
            gain += factor;
    }
    sum += econ::income_trade(b, gain);
    *out = sum;
    return true;
}

float GalacticSim::player_income(int32_t player, bool consume) {
    if (!valid_player(player)) return 0.0f;
    const FactionRules& fr = faction_of(player);
    if (fr.is_neutral || !fr.can_control_planets || !fr.is_playable) return 0.0f;  // [H]
    float s = 0.0f;
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        if (!planets_[i].is_planet) continue;
        if (planets_[i].owner == player) {
            s += planet_income(i, false);
        } else if (planets_[i].corruption != kCorruptionNone && fr.benefits_from_corruption) {
            const float pct = econ::corruption_income_pct(rules_->constants, planets_[i].corruption);
            if (pct > 0.0f) {
                const float g = planet_income(i, true) * pct;
                if (g > 0.0f) s += g;
            }
        }
        if (planets_[i].siphon_player == player) {
            planet_income(i, false);  // refreshes the siphon amount first [H]
            s += planets_[i].siphon_amount;
        }
        if (fr.benefits_from_corruption && planets_[i].piracy_pool > 0.0f) {
            s += planets_[i].piracy_pool;
            if (consume) planets_[i].piracy_pool = 0.0f;  // first such player takes the pool [H]
        }
    }
    return s;
}

void GalacticSim::fiscal_cycle() {
    // GE 1.2 [H]
    last_income_.assign(players_.size(), 0.0f);  // A2 galactic: the raw cycle income per player
    // A2 gal t03 (A2GAL_READINGS 1.1) [H]: the AI income tick fires per player inside the payment loop, right after
    // that player's Add_Credits, with the raw Player_Income I (before the AI Credit_Multiplier, the zero floor and the
    // cap clamp), only for a non-human AI player, and never on a zero-income cycle. The accrual (0x614340) belongs to
    // engine/ai: it listens through the income hooks; listeners only read the sim.
    const std::vector<std::pair<uint32_t, IncomeHook>> hooks = hooks_.income;  // a listener may register another
    IncomeTick tick;
    tick.period_seconds = rules_->constants.fiscal_cycle_seconds;  // T = Fiscal_Cycle_Time_In_Secs (AI_GALACTIC_3 §8)
    tick.day = cycle_counter_ + 1;  // the day this cycle completes (the counter itself increments after the loop)
    tick.frame = frame_;
    for (size_t i = 0; i < players_.size(); ++i) {
        const float income = player_income(static_cast<int32_t>(i), true);
        if (income == 0.0f) continue;  // no Add_Credits, no AI tick [H]
        add_credits(static_cast<int32_t>(i), income, false);
        last_income_[i] = income;
        if (!players_[i].ai || players_[i].human) continue;
        tick.player = static_cast<int32_t>(i);
        tick.gain = income;
        for (const auto& h : hooks) h.second(tick);
    }
    last_cycle_frame_ = next_cycle_frame_;
    next_cycle_frame_ += econ::fiscal_period_frames(rules_->constants.fiscal_cycle_seconds);
    ++cycle_counter_;
    // q6 t21 (Q6_T15 "ELIM C") [H]: Cycles_Elapsed is tested at each week rollover, every player in order, first pass
    // wins. [port] right after the counter increments (before the black-market reroll and the day event).
    victory_tests({VictoryCondition::CyclesElapsed});
    // Black-market reroll, planet order, one draw per qualifying planet. OPEN ITEM [M] (GE 7 item 2): the
    // original draws from the LCG at 0x140a13e24; MAIN_LOOP 3.x calls it "a per-planet random value from the
    // synchronized RNG", so the port uses the session's synced SimRng.
    for (PlanetState& p : planets_) {
        if (!p.is_planet || !p.black_market_influences) continue;
        p.black_market = p.destroyed ? 1.0f
                                     : rng_->range_float(rules_->constants.black_market_min, rules_->constants.black_market_max);
    }
    GalacticEvent ev;
    ev.kind = GalacticEventKind::GalacticDayPassed;
    ev.value = cycle_counter_;
    emit(ev);
}

// ---- ownership ----------------------------------------------------------------------------------------------

// gal1 t01 (BKG1_RE_ANSWERS 9.1 step 7, 9.2 steps 4-5) [H]: after the physical sources come residual influence, then the
// political leaning (only when the planet's Political_Control is above 0: its Political_Faction's player), then the first
// neutral player.
int32_t GalacticSim::derive_owner(PlanetIndex planet) const {
    const int32_t o = physical_owner(planet);
    if (o != kNoPlayer) return o;
    const int32_t r = residual_owner(planet);
    if (r != kNoPlayer) return r;
    const PlanetState& p = planets_[planet];
    if (political_control_level(planet) > 0) {
        const int32_t l = player_of_faction(rules_->types[p.type].political_faction);
        if (l != kNoPlayer) return l;
    }
    return neutral_player_;
}

// 0x3f3830 step 7 [H]: with no physical owner, the previous applied owner (D +0x6C) stays when the planet is not destroyed,
// its type has Planet_Retains_Residual_Influence and that owner is set. [port] Before the first ownership pass D +0x6C is
// the setup's starting owner (GalacticSetup::leaning, else the player of the planet's first starting force) [L], so a planet
// held at the start only from orbit keeps that player.
int32_t GalacticSim::residual_owner(PlanetIndex planet) const {
    const PlanetState& p = planets_[planet];
    const int32_t previous = p.initialised ? p.owner : (p.leaning != neutral_player_ ? p.leaning : kNoPlayer);
    if (!valid_player(previous) || p.destroyed) return kNoPlayer;
    if (p.type >= rules_->types.size() || !rules_->types[p.type].retains_residual_influence) return kNoPlayer;
    return previous;
}

// 0x3f5710 [H]: the planet type's Political_Control (+0x79C) clamped to 0..5; mcx6 STATISTIC_CHANGE POLITICAL_CONTROL
// (§1.17): the planet's written value (+0x22c, 0x3734d0) replaces the type's.
int32_t GalacticSim::political_control_level(PlanetIndex planet) const {
    const PlanetState& p = planets_[planet];
    if (p.type >= rules_->types.size()) return 0;
    const int32_t written = story_.gates.stat(story_.gates.political_control, planet);
    return std::clamp(written != StoryGates::kUnsetStat ? written : rules_->types[p.type].political_control, 0, 5);
}

// Steps 1-5 of GE 4.1 (0x3f3830): the owner from a physical source, kNoPlayer when none (bkg2 b0125: the clamp floor of the
// target political control is 1 only with such an owner).
int32_t GalacticSim::physical_owner(PlanetIndex planet) const {
    // GE 4.1 precedence [M].
    const PlanetState& p = planets_[planet];
    for (ObjectHandle s : p.structures)  // 1. ground base (level = structure count [M])
        if (store_->alive(s)) return store_->owner(s);
    for (ObjectHandle u : p.surface)  // 2. first non-hidden ground unit (OI galactic: galactic stealth, SG 2.2)
        if (store_->alive(u) && !hidden(u)) return store_->owner(u);
    if (p.starbase_level > 0 && valid_player(p.starbase_owner)) return p.starbase_owner;  // 3.
    for (uint32_t q = 0; q < 2; ++q)  // 4. active production (head of ground, then space) [M]
        if (!p.queue[q].empty()) return p.queue[q][0].player;
    // 5. orbital control: only when the surface test 0x375220 fails [H], which includes a destroyed planet (STRATEGIC_GAPS
    // 1.3 step 24; BT §3.3a probe: Kuat destroyed by the TSW, the Rebels retreated, the Death Star alone in orbit -> Empire).
    if (!surface_accessible(planet))
        for (uint32_t f : p.orbit)
            if (fleets_[f].alive && !fleets_[f].moving) return fleets_[f].owner;
    return kNoPlayer;
}

// bkg2 b0125 (BKG1_RE_ANSWERS 9: 0x3f3830 / 0x3f6af0 / 0x3f6df0) [H]: the target is the planet's breakdown map reduced as
// "the largest entry of each group, summed over the groups", clamped to [lo, hi] and then to [0, 5]:
//   group 0 leaning: the planet type's Political_Control v (0..5), -v when the owner's faction is not Political_Faction;
//   group 1 presence: the ground-base level, ground troops (1 when a non-hidden unit is on the surface), the starbase
//     level, the orbital claim (1 when the owner came from orbit), capital ships min(s, 1) for s >= 0, where s is the
//     Political_Control of the units in orbit, + for the owner's and - for anyone else's;
//   group 2 enemy fleets: -1 when s <= -1;
//   groups 5..12: one per ground structure, then orbital structure (the starbase), with Political_Control != 0 (8 at most);
//   group 13 trade routes: Political_Control_Gain of each route whose neighbour is held by the owner or an ally with
//     control > 0, when both controls are >= 1.
// lo = 1 with a physical owner (GE 4.1 steps 1-5), else 0; hi = the owner faction's Planet_Max_Political_Control_For_Faction
// (5 when absent or below lo). FoC data sets every Political_Control and route gain to 0 and lists no maximum, so an owned
// planet gets max(1, ground-base level, starbase level, troops). The orbit sum s uses the physical owner (0x3f3830 step 6,
// before residual influence), so neutral troops count as an owner; the leaning sign uses the physical or residual owner
// (0x3f6af0 step 4 runs after 0x3f3830), and no such owner gives +v. A residual-influence owner (gal1 t01)
// counts as owned: lo = 1 and the RESIDUAL_INFLUENCE presence entry 1; a leaning owner does not. [port] A residual owner that
// is the neutral player does not, which keeps an empty neutral planet at 0 (BKG1_RE_ANSWERS 9.5).
int32_t GalacticSim::target_political_control(PlanetIndex planet, int32_t derived) const {
    const PlanetState& p = planets_[planet];
    const TypeInfo* pt = p.type < rules_->types.size() ? &rules_->types[p.type] : nullptr;
    const int32_t physical = physical_owner(planet);
    const int32_t residual = physical == kNoPlayer ? residual_owner(planet) : kNoPlayer;
    const int32_t owner = physical != kNoPlayer ? physical : (residual != neutral_player_ ? residual : kNoPlayer);
    // group 1 presence
    int32_t presence = ground_base_level(planet);
    bool troops = false;
    for (ObjectHandle u : p.surface) troops = troops || (store_->alive(u) && !hidden(u));
    if (troops) presence = std::max(presence, 1);
    if (p.starbase_level > 0) presence = std::max(presence, p.starbase_level);
    const bool owned_on_ground = ground_base_level(planet) > 0 || troops || p.starbase_level > 0;
    bool from_ground = owned_on_ground;
    for (uint32_t q = 0; q < 2 && !from_ground; ++q) from_ground = !p.queue[q].empty();
    if (!from_ground && owner != kNoPlayer) presence = std::max(presence, 1);  // ORBITAL_CONTROL or RESIDUAL_INFLUENCE
    int32_t s = 0;
    for (uint32_t f : p.orbit) {
        if (!fleets_[f].alive) continue;
        for (ObjectHandle u : fleets_[f].contents) {
            if (!store_->alive(u)) continue;
            const uint32_t ut = static_cast<uint32_t>(store_->type(u));
            const int32_t pc = ut < rules_->types.size() ? rules_->types[ut].political_control : 0;
            s += physical != kNoPlayer && store_->owner(u) == physical ? pc : -pc;
        }
    }
    int32_t sum = 0;
    if (s >= 0) presence = std::max(presence, std::min(s, 1));  // CAPITAL_SHIPS
    // group 0 leaning
    if (pt) {
        const int32_t v = political_control_level(planet);
        if (v > 0) {
            const int32_t known = physical != kNoPlayer ? physical : residual;
            const bool other = valid_player(known) && players_[static_cast<size_t>(known)].faction != pt->political_faction;
            sum += other ? -v : v;
        }
    }
    sum += presence;
    if (s <= -1) sum += -1;  // group 2 ENEMY_FLEETS
    // groups 5..12 structures
    int32_t groups = 0;
    std::vector<ObjectHandle> structs = p.structures;
    if (p.starbase) structs.push_back(p.starbase);
    for (ObjectHandle o : structs) {
        if (groups >= 8 || !store_->alive(o)) continue;
        const uint32_t ot = static_cast<uint32_t>(store_->type(o));
        const int32_t pc = ot < rules_->types.size() ? rules_->types[ot].political_control : 0;
        if (pc == 0) continue;
        sum += pc;
        ++groups;
    }
    // group 13 trade routes
    for (uint32_t r : p.links) {
        const PlanetIndex nb = map_.routes.point_a[r] == planet ? map_.routes.point_b[r] : map_.routes.point_a[r];
        if (!valid_planet(nb)) continue;
        const PlanetState& n = planets_[nb];
        const Relation rel = valid_player(derived) && valid_player(n.owner) ? relation(derived, n.owner) : Relation::Enemy;
        if ((rel == Relation::Self || rel == Relation::Ally) && n.control > 0.0f && n.control >= 1.0f && p.control >= 1.0f)
            sum += static_cast<int32_t>(map_.routes.political_control_gain[r]);
    }
    const int32_t lo = owner != kNoPlayer ? 1 : 0;
    int32_t hi = 5;
    if (valid_player(owner) && pt) {
        const uint32_t fi = players_[static_cast<size_t>(owner)].faction;
        for (const auto& [f, m] : pt->max_political_control)
            if (f == fi) {
                hi = m;
                break;
            }
        if (hi < lo) hi = 5;
    }
    return std::clamp(std::clamp(sum, lo, hi), 0, 5);
}
void GalacticSim::apply_ownership(PlanetIndex planet, int32_t derived) {
    PlanetState& p = planets_[planet];
    const EconomyConstants& c = rules_->constants;
    // bkg2 b0125: the breakdown target (target_political_control), passed on as float(target) (0x3fe529) [H].
    p.target_control = static_cast<float>(target_political_control(planet, derived));
    if (!p.initialised) {
        p.initialised = true;
        p.owner = derived;
        p.control = p.target_control;
        // The Benefits_From_Corruption type-3 start is first_political_corruption, run by start() after the
        // Corruption_Level_Override loop (MCX4_GAL2_RE_ANSWERS Q2).
        return;
    }
    // galab t07 (GA §6.1): an adverse update (a new owner, or a target below the current control; tested before the
    // flip, as is the protection list) skips the ramp step while Political_Control_Protection holds the planet
    // (0x3fb040 -> 0x4b8510) [H].
    const bool shielded = (derived != p.owner || p.target_control < p.control) && political_control_protected(planet);
    if (derived != p.owner) {
        const int32_t old = p.owner;
        p.owner = derived;
        p.control = 0.0f;  // flips at once with control 0 [M]
        on_owner_change(planet, old);
    }
    if (shielded) return;
    // Ramp (0x4adab0), one elapsed frame per service.
    const TypeInfo& ti = rules_->types[p.type];
    const ForceSide side = valid_player(p.owner) ? faction_of(p.owner).force_alignment : ForceSide::Neutral;
    // Tarkin's Political_Transition_Bonus entries multiply in (0x4adab0 product over categories) [M: the
    // alignment factor is taken as its own category].
    const float m = econ::influence_alignment_factor(side, ti.the_force, ti.force_strength, c.influence_alignment_bonus,
                                                     c.influence_alignment_penalty) *
                    political_transition_factor(planet);
    const float before = p.control;
    p.control = econ::political_ramp(p.control, p.target_control,
                                     econ::political_delta(1, m, c.political_control_change_seconds));
    // GE 4.2: dropping from >= 1 to < 1 calls 0x403490 for both queues ([M] "re-checks the head"): no
    // observable effect is modelled yet.
    (void)before;
}

void GalacticSim::first_political_corruption(PlanetIndex planet) {
    // 0x3fb040's first-call block [H] (MCX4_GAL2_RE_ANSWERS Q2): an owner with Benefits_From_Corruption makes the planet
    // type 3 whatever its current type (an override below 1 does not keep it clean), with no transition timer, then the
    // type-3 completion effects with P = that owner: the unlock add (idempotent, 0x27f860), the success credit bonus
    // (paid again after an override >= 1, T09 Q1 site 0x3fbeda) and the visuals 0x3ff230 (GRC 4.3). #68 [H]: the block
    // also appends the type-3 per-planet tactical upgrades (every player's faction one, then the owner's planet one) and
    // removes none, whatever the old type.
    PlanetState& p = planets_[planet];
    if (!benefits(p.owner)) return;
    const int8_t old = p.corruption;
    const int32_t old_player = p.corrupting_player;
    p.corruption = kCorruptionRacketeering;
    p.corrupting_player = p.owner;
    if (old != kCorruptionRacketeering || old_player != p.owner) corruption_unlocks(planet, old, old_player);
    pay_corruption_bonus(planet, kCorruptionRacketeering, p.owner);
    corruption_upgrades(planet, kCorruptionRacketeering, kCorruptionNone, p.owner);
    rebuild_corruption_pairs(planet);
}

void GalacticSim::on_owner_change(PlanetIndex planet, int32_t old_owner) {
    PlanetState& p = planets_[planet];
    const int32_t now_owner = p.owner;
    p.leaning = now_owner;  // [port] the last applied owner; derive_owner reads it only before the first pass
    // GE 4.2 order [H]: visibility (not modelled), store event + story event (S4 stream); 4. credit caps.
    {
        GalacticEvent ev;
        ev.kind = GalacticEventKind::PlanetOwnerChanged;
        ev.planet = planet;
        ev.player = now_owner;
        ev.other_player = old_owner;
        emit(ev);
    }
    recompute_credit_caps();
    // 5. conflict list (battles are tactical). 6. capture bonus to a playable new owner [M amount]: #1239 (0x3fb5xx [H]) once
    // per player and planet type - the type joins the player's list (0x27f900) and the bonus is paid only when it was new.
    if (!p.destroyed && now_owner >= 0 && static_cast<size_t>(now_owner) < players_.size() && faction_of(now_owner).is_playable) {
        std::vector<uint32_t>& paid = players_[static_cast<size_t>(now_owner)].capture_bonus_types;
        if (std::find(paid.begin(), paid.end(), p.type) == paid.end()) {
            paid.push_back(p.type);
            add_credits(now_owner, static_cast<float>(rules_->types[p.type].capture_bonus), true);
        }
    }
    // 8. corruption (GRC 4.3 [H]): 10 s transitions begun directly (0x4b72e0 / 0x4b7260, no 0x3ff230 rebuild). Gain
    // to type 3 when the new owner benefits, the old did not and no gain runs (after Cancel, the planet clean);
    // removal when the old owner benefited and the new one (or no owner) does not (after Cancel, still corrupted).
    // The type, unlocks and the CorruptionChanged event follow at completion (planet service).
    const bool old_b = benefits(old_owner), new_b = benefits(now_owner);
    if (new_b && !old_b && !p.corruption_protected) {
        cancel_corruption_transition(planet);
        if (p.corruption == kCorruptionNone) begin_gain_raw(planet, 10.0f, kCorruptionRacketeering, now_owner);
    } else if (!new_b && old_b) {
        cancel_corruption_transition(planet);
        if (p.corruption != kCorruptionNone) begin_removal_raw(planet, 10.0f);
    }
    // 9. a siphon by the new owner ends.
    if (p.siphon_player == now_owner) p.clear_siphon();
    // galab §4 / §5: the owner-changed signal moves the planet's held bonuses (vf21) [port order: after the siphon step].
    move_planet_bonuses(planet);
    // GE 2.8: the space queue is re-evaluated at level 0 [M]. The ground queue's entries of other players are dropped
    // without refund ([L]: 0x2bff60 not traced).
    reevaluate_queue(planet, kSpaceQueue, 0);
    // a2j t06 (legacy docs/re/A2J_T03_INCOME.md §2) [M]: the starbase owner D +0x13c is reset only together with the starbase handle
    // (0x4bda40, BATTLE_TRANSITIONS §3.3a; Change_Owner 0x3f7280 and the revolt 0x3f98a0 call it, GE 2.8 / 4.2). The
    // derived-owner change 0x3fb040 (GE 4.2 "On an owner change") does not touch it, so a starbase that outlives the
    // owner change keeps its owner. Without a starbase object the field is already -1 (every destroy path clears it).
    if (!store_->alive(p.starbase)) p.starbase_owner = kNoPlayer;
    auto& g = p.queue[kGroundQueue];
    const bool head_gone = !g.empty() && g[0].player != now_owner;
    for (const BuildEntry& e : g)
        if (e.player != now_owner) emit_cancel(planet, kGroundQueue, e, false, false);  // owner-change wipe: silent
    g.erase(std::remove_if(g.begin(), g.end(), [now_owner](const BuildEntry& e) { return e.player != now_owner; }),
            g.end());
    if (head_gone && !g.empty()) restart_head(g[0]);
    // q6 t21 (Q6_T15 "ELIM C", 0x3fb040 tail) [H]: the planet's derived owner changed (never at its first assignment,
    // apply_ownership's `initialised` branch): types 0 / 1 / 4 / 5 / 9 for every player in player order, first pass wins.
    victory_tests({VictoryCondition::AllPlanetsControlled, VictoryCondition::OpponentControlsNoPlanets,
                   VictoryCondition::PercentageControl, VictoryCondition::ConquerEnemyHomeworldAndLeader,
                   VictoryCondition::ControlNamedPlanets});
}

// ---- production -----------------------------------------------------------------------------------------------

int32_t GalacticSim::queue_kind_of(const TypeInfo& t) const {
    // GE 2.1 [H]: ground = Required_Ground_Base_Level != 0 or a ground structure; space = needs a starbase
    // level or is a level-1 base type; anything else cannot be queued.
    // OI galactic: the dummy behaviour (0x5F ground structure, 0x5C starbase) when known (SG 1.3 step 5).
    if (t.required_ground_base != 0 || is_ground_structure_type(t)) return kGroundQueue;
    if (t.required_star_base != 0 || (is_star_base_type(t) && t.base_level == 1)) return kSpaceQueue;
    return -1;
}

bool GalacticSim::prerequisites_met(int32_t player, PlanetIndex planet, const TypeInfo& t, bool at_enqueue) const {
    // Re-evaluation (at_enqueue = false): affiliation, player tech level, locks. Enqueue / buildable use the full
    // buildability order (build_check, OI galactic, SG 1.3).
    if (at_enqueue) return build_check(player, planet, static_cast<uint32_t>(&t - rules_->types.data())).ok;
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (!t.affiliation.empty() && std::find(t.affiliation.begin(), t.affiliation.end(), ps.faction) == t.affiliation.end())
        return false;
    // Tech level (REMAINING_GAPS finding 3: no unlocked-list bypass; unlocks only release Build_Initially_Locked).
    if (t.tech_level > ps.tech_level) return false;
    // P4 sim: Lock_Tech list (hack step 1 / story LOCK_UNIT / Lua Lock_Tech) and Build_Initially_Locked.
    if (build_locked(player, static_cast<uint32_t>(&t - rules_->types.data()))) return false;
    (void)planet;
    return true;
}

float GalacticSim::production_bonus(int32_t player, PlanetIndex planet, uint32_t type, bool time) const {
    // A2K_T01_BUILD_COST_RE 1.2 / 1.3. Retail keeps per-type tables (player +0x238, planet production behaviour +0x88 /
    // +0x48) written by Reduce_Production_Price / _Time abilities on apply and cleared on remove. [port choice, RE open
    // points 2-3] The tables are not stored: they are derived here from the holders present at query time, which is
    // the same as "applied while the holder is there" with add / remove on creation, arrival, departure, death and
    // owner change, and needs no save state:
    //   * planet-local (Galaxy_Wide No): the planet's own abilities (PLANETS.XML) and the live objects at the planet
    //     owned by the planet owner (structures, starbase, surface, stationary orbit fleets); none on a destroyed planet;
    //   * player-wide (Galaxy_Wide Yes): the live objects of `player` anywhere (planets and every fleet, moving too)
    //     and the abilities of the planets `player` owns (also for planets: Galaxy_Wide is honoured as written).
    //   * applicability 0x48d070: excluded types never, listed types, else the category mask; "All" = every type; only
    //     types with Build_Cost_Credits > 0 (as the apply loop).
    // The fold is order independent within a category (max) and runs in ascending category order across categories.
    if (special().production.empty() || !valid_planet(planet) || type >= rules_->types.size()) return 0.0f;
    const TypeInfo& t = rules_->types[type];
    if (t.build_cost <= 0) return 0.0f;
    const SpecialAbilityClass want = time ? SpecialAbilityClass::ReduceTime : SpecialAbilityClass::ReducePrice;
    const float cap = std::bit_cast<float>(0x3f7fffefu);  // step 5's bound (below)
    // max per category is order independent and idempotent: each ability counts once, local and player-wide alike
    const auto fold = [&](const std::vector<uint32_t>& held, auto&& add) {
        for (uint32_t ai : held) {
            const SpecialAbilityDef& a = special().production[ai];
            if (a.cls != want || !SpecialRules::production_applies(a, type, t.categories)) continue;
            add(a.stacking_category, a.production_reduction);
        }
    };
    const auto sum_sorted = [](auto& cats) {  // ascending category order (unique keys), then summed
        std::sort(cats.begin(), cats.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        float bonus = cats.front().second;
        for (size_t i = 1; i < cats.size(); ++i) bonus = bonus + cats[i].second;
        return bonus;
    };
    if (query_memo_) {
        // a run of const queries: the planet's local list and the player-wide part per (player, type, time) once
        QueryMemo& m = *query_memo_;
        if (m.local_ready.size() != planets_.size()) {
            m.local_ready.assign(planets_.size(), 0);
            m.local_production.assign(planets_.size(), {});
        }
        if (!m.local_ready[planet]) {
            collect_local_production(planet, m.local_production[planet]);
            m.local_ready[planet] = 1;
        }
        const QueryMemo::PlayerBonus* pb = nullptr;
        if (valid_player(player)) {
            const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(player)) << 33) | (static_cast<uint64_t>(type) << 1) |
                                 (time ? 1u : 0u);
            auto it = m.player_bonus.find(key);
            if (it == m.player_bonus.end()) {
                auto& players = m.production;
                auto pl = std::find_if(players.begin(), players.end(), [&](const auto& e) { return e.first == player; });
                if (pl == players.end()) {
                    players.emplace_back(player, std::vector<uint32_t>{});
                    collect_player_production(player, players.back().second);
                    pl = players.end() - 1;
                }
                QueryMemo::PlayerBonus part;
                fold(pl->second, [&](int32_t cat, float v) {
                    auto c = std::find_if(part.cats.begin(), part.cats.end(), [&](const auto& x) { return x.first == cat; });
                    if (c == part.cats.end()) part.cats.emplace_back(cat, v);
                    else c->second = std::max(c->second, v);
                });
                if (!part.cats.empty()) {
                    std::vector<std::pair<int32_t, float>> sorted = part.cats;
                    const float bonus = sum_sorted(sorted);
                    part.alone = bonus >= 1.0f ? cap : bonus;
                }
                it = m.player_bonus.emplace(key, std::move(part)).first;
            }
            pb = &it->second;
        }
        // the local records, merged into a copy of the player-wide part (a small buffer: few stacking categories)
        constexpr size_t kInline = 32;
        std::array<std::pair<int32_t, float>, kInline> buf;
        size_t n = 0;
        bool overflow = false, local_record = false;
        const auto add = [&](int32_t cat, float v) {
            for (size_t i = 0; i < n; ++i)
                if (buf[i].first == cat) {
                    buf[i].second = std::max(buf[i].second, v);
                    return;
                }
            if (n == kInline) overflow = true;
            else buf[n++] = {cat, v};
        };
        fold(m.local_production[planet], [&](int32_t cat, float v) {
            if (!local_record && pb)
                for (const auto& [pc, pv] : pb->cats) add(pc, pv);
            local_record = true;
            add(cat, v);
        });
        if (!local_record) return pb ? pb->alone : 0.0f;
        if (!overflow) {
            std::span<std::pair<int32_t, float>> cats(buf.data(), n);
            float bonus = sum_sorted(cats);
            if (bonus > cap || bonus >= 1.0f) bonus = cap;
            return bonus;
        }
        // more categories than the buffer holds: the plain fold below
    }
    std::vector<std::pair<int32_t, float>> best;  // stacking category -> largest value
    bool local_record = false;
    const auto into_best = [&](int32_t cat, float v) {
        auto it = std::find_if(best.begin(), best.end(), [&](const auto& x) { return x.first == cat; });
        if (it == best.end()) best.emplace_back(cat, v);
        else it->second = std::max(it->second, v);
    };
    {
        std::vector<uint32_t> held;
        collect_local_production(planet, held);
        fold(held, [&](int32_t cat, float v) {
            local_record = true;
            into_best(cat, v);
        });
        if (valid_player(player)) {
            collect_player_production(player, held);
            fold(held, into_best);
        }
    }
    if (best.empty()) return 0.0f;
    float bonus = sum_sorted(best);
    // Bounds (step 5): a planet-local record carries the upper bound 0x3f7fffef (~0.999999); bonus >= 1 is capped too.
    if ((local_record && bonus > cap) || bonus >= 1.0f) bonus = cap;
    return bonus;
}

void GalacticSim::collect_local_production(PlanetIndex planet, std::vector<uint32_t>& out) const {
    out.clear();
    if (special().production.empty() || !valid_planet(planet)) return;
    const PlanetState& p = planets_[planet];
    if (p.destroyed || !valid_player(p.owner)) return;
    const auto take = [&](const TypeSpecial& ts) {
        for (uint32_t ai : ts.production)
            if (!special().production[ai].galaxy_wide && std::find(out.begin(), out.end(), ai) == out.end()) out.push_back(ai);
    };
    const auto holder = [&](ObjectHandle h) {
        const TypeSpecial& ts = special_type(h);
        if (ts.production.empty() || !store_->alive(h) || store_->owner(h) != p.owner) return;
        take(ts);
    };
    take(special().type(p.type));
    for (ObjectHandle s : p.structures) holder(s);
    holder(p.starbase);
    for (ObjectHandle u : p.surface) holder(u);
    for (uint32_t f : p.orbit)
        if (fleets_[f].alive && !fleets_[f].moving && fleets_[f].owner == p.owner)
            for (ObjectHandle m : fleets_[f].contents) holder(m);
}

// The player-wide holders of production_bonus: max per category is order independent and idempotent, so each
// galaxy-wide ability is kept once and the per-type filter (class, applicability) runs on the short list.
void GalacticSim::collect_player_production(int32_t player, std::vector<uint32_t>& out) const {
    out.clear();
    if (special().production.empty() || !valid_player(player)) return;
    const auto take = [&](const TypeSpecial& ts) {
        for (uint32_t ai : ts.production)
            if (special().production[ai].galaxy_wide && std::find(out.begin(), out.end(), ai) == out.end()) out.push_back(ai);
    };
    const auto holder = [&](ObjectHandle h) {
        const TypeSpecial& ts = special_type(h);
        if (ts.production.empty() || !store_->alive(h) || store_->owner(h) != player) return;
        take(ts);
    };
    for (const PlanetState& q : planets_) {
        if (!q.is_planet) continue;
        if (q.owner == player && !q.destroyed) take(special().type(q.type));
        for (ObjectHandle s : q.structures) holder(s);
        holder(q.starbase);
        for (ObjectHandle u : q.surface) holder(u);
    }
    for (const FleetState& f : fleets_)
        if (f.alive && f.owner == player)
            for (ObjectHandle m : f.contents) holder(m);
}

GalacticSim::QueryScan::QueryScan(const GalacticSim& g) : g_(g) {
    if (!g_.query_memo_) {
        memo_ = std::make_unique<QueryMemo>();
        g_.query_memo_ = memo_.get();
    }
}

GalacticSim::QueryScan::~QueryScan() {
    if (memo_) g_.query_memo_ = nullptr;
}

float GalacticSim::build_time_for(int32_t player, PlanetIndex planet, uint32_t type) const {
    if (query_memo_) {
        const uint64_t key = (static_cast<uint64_t>(static_cast<uint16_t>(player)) << 48) |
                             (static_cast<uint64_t>(static_cast<uint16_t>(planet)) << 32) | type;
        if (query_memo_->build_time_key == key) return query_memo_->build_time;
        const float v = build_time_compute(player, planet, type);
        query_memo_->build_time_key = key;
        query_memo_->build_time = v;
        return v;
    }
    return build_time_compute(player, planet, type);
}

float GalacticSim::build_time_compute(int32_t player, PlanetIndex planet, uint32_t type) const {
    const TypeInfo& t = rules_->types[type];
    const PlanetState& p = planets_[planet];
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    const FactionRules& fr = faction_of(player);
    econ::BuildTimeInputs in;
    in.build_time_seconds = t.build_time_seconds;
    in.production_speed_factor = rules_->constants.production_speed_factor;
    in.planet_bonus = production_bonus(player, planet, type, true);  // m_planet = 1 - bonus (0x55a010)
    // A2K_T01_BUILD_COST_RE 2.1 step 4 [H]: m_tech only for space-queue items (cost >= 1, no ground base level, not a
    // ground structure, and a star base level or a level-1 starbase type), never ground units.
    in.tech_factor_applies = t.build_cost >= 1 && queue_kind_of(t) == kSpaceQueue;
    in.starbase_level = p.starbase_level;
    in.tech_level = t.tech_level;
    in.base_vs_tech = &rules_->constants.base_vs_tech;
    if (ps.ai && !ps.human && ps.difficulty < rules_->difficulties.size())
        in.ai_multiplier = rules_->difficulties[ps.difficulty].galactic_build_time_multiplier;
    if (!fr.benefits_from_corruption) in.corruption_multiplier = fr.corruption_time_mult[corrupted(planet) ? 1 : 0];
    if (t.reduced_by_factories) {
        // each structure (and the starbase) counts once per listing of its type; the store is read once per object,
        // not once per listed type (Thrawn's Revenge lists dozens of yards against a full surface: ~18 ms a solve)
        const auto& req = t.required_special_structures;
        const std::vector<uint32_t>* sorted = nullptr;  // in a query scope: the list sorted once per type
        if (query_memo_ && req.size() > 8) {
            auto [it, fresh] = query_memo_->sorted_required.try_emplace(type);
            if (fresh) {
                it->second = req;
                std::sort(it->second.begin(), it->second.end());
            }
            sorted = &it->second;
        }
        const auto listed = [&](ObjectHandle s) {
            if (!store_->alive(s)) return 0;
            const uint32_t st = static_cast<uint32_t>(store_->type(s));
            if (sorted) {
                const auto [lo, hi] = std::equal_range(sorted->begin(), sorted->end(), st);
                return static_cast<int32_t>(hi - lo);
            }
            return static_cast<int32_t>(std::count(req.begin(), req.end(), st));
        };
        int32_t count = 0;
        if (!req.empty()) {
            for (ObjectHandle s : p.structures) count += listed(s);
            count += listed(p.starbase);
        }
        in.factories = std::max(1, count);
    }
    in.cheat = ps.cheat;
    return econ::build_time(in);
}

int32_t GalacticSim::build_cost_for(int32_t player, PlanetIndex planet, uint32_t type) const {
    const TypeInfo& t = rules_->types[type];
    const FactionRules& fr = faction_of(player);
    const float m_corr = fr.benefits_from_corruption ? 1.0f : fr.corruption_price_mult[corrupted(planet) ? 1 : 0];
    const float m_tech = t.advances_tech != 0 ? std::max(0.0001f, players_[static_cast<size_t>(player)].tech_cost_mult) : 1.0f;
    // A2K_T01_BUILD_COST_RE 1.1: cost = m_planet_cost x base x m_corr x m_techupg, max(1, x), round half away.
    return econ::build_cost(t.build_cost, 1.0f - production_bonus(player, planet, type, false), m_corr, m_tech);
}

void GalacticSim::restart_head(BuildEntry& e) const {
    e.start = frame_;
    e.duration = econ::timer_frames(e.build_time);
    e.remaining = econ::timer_remaining_seconds(e.start, e.duration, frame_);
}

RejectReason GalacticSim::check_enqueue(int32_t player, PlanetIndex planet, uint32_t type, int32_t* cost_out) const {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet)) return RejectReason::InvalidTarget;
    if (type >= rules_->types.size()) return RejectReason::Malformed;
    const TypeInfo& t = rules_->types[type];
    if (t.build_cost < 1) return RejectReason::NotAllowed;  // [H]
    const int32_t q = queue_kind_of(t);
    if (q < 0) return RejectReason::NotAllowed;
    // OI galactic: buildability 0x2804d0 in the SG 1.3 order (steps 1-5 -> NotAllowed, 10 -> NotOwner, else
    // PrerequisitesUnmet).
    const BuildCheck bc = build_check(player, planet, type, false);
    if (!bc.ok) return bc.step <= 5 ? RejectReason::NotAllowed : bc.step == 10 ? RejectReason::NotOwner : RejectReason::PrerequisitesUnmet;
    const auto& queue = planets_[planet].queue[static_cast<size_t>(q)];
    const PlayerState& ps = players_[static_cast<size_t>(player)];
    if (ps.human && static_cast<int32_t>(queue.size()) >= rules_->constants.max_build_queue) return RejectReason::QueueFull;
    // 3. population legality 0x2ac320 (A2 galactic, AI_GALACTIC_3 §3.5): humans, or AI with AI_Uses_Galactic_Pop_Cap.
    if (population_capped(player) && t.population > population_room(player)) return kRejectPopulationCap;
    const int32_t cost = build_cost_for(player, planet, type);
    const bool payg = pays_as_you_go(player);
    if (!payg && ps.account.credits < static_cast<float>(cost)) return RejectReason::CannotAfford;  // [M]
    if (cost_out) *cost_out = cost;
    return RejectReason::None;
}

RejectReason GalacticSim::enqueue(int32_t player, PlanetIndex planet, uint32_t type) {
    int32_t cost = 0;
    const RejectReason why = check_enqueue(player, planet, type, &cost);
    if (why != RejectReason::None) return why;
    const int32_t q = queue_kind_of(rules_->types[type]);
    auto& queue = planets_[planet].queue[static_cast<size_t>(q)];
    const bool payg = pays_as_you_go(player);
    BuildEntry e;
    e.type = type;
    e.build_time = build_time_for(player, planet, type);
    e.player = player;
    e.cost = static_cast<float>(cost);
    e.serial = ++next_build_serial_;
    restart_head(e);  // timer starts at the current frame for T [H]
    if (!payg) add_credits(player, -e.cost, false);  // 0x3fff70: notify off (A2K_T10_CREDIT_NOTIFY_RE Q3)
    queue.push_back(e);
    emit_production(GalacticEventKind::ProductionBegin, planet, static_cast<uint32_t>(q), e, -1);
    return RejectReason::None;
}

RejectReason GalacticSim::cancel(int32_t player, PlanetIndex planet, uint32_t queue, uint32_t index, bool refund) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet) || queue > 1) return RejectReason::InvalidTarget;
    auto& qv = planets_[planet].queue[queue];
    if (index >= qv.size()) return RejectReason::InvalidTarget;
    if (qv[index].player != player) return RejectReason::NotOwner;
    const BuildEntry e = qv[index];
    qv.erase(qv.begin() + static_cast<std::ptrdiff_t>(index));
    if (refund)  // through Add_Credits with notify: AI refunds get Credit_Multiplier again (quirk) [H]
        add_credits(e.player, econ::refund_amount(pays_as_you_go(e.player), e.remaining, e.build_time, e.cost), true);
    if (index == 0 && !qv.empty()) restart_head(qv[0]);
    // #67 t04: a queue cancel (0x403770 / 0x403900 / 0x4035d0: the command, the AI, the production and ground-base
    // sabotages) voices the line
    emit_cancel(planet, queue, e, refund, true);
    return RejectReason::None;
}

void GalacticSim::reevaluate_queue(PlanetIndex planet, uint32_t queue, int32_t level) {
    if (!valid_planet(planet) || queue > 1) return;
    auto& qv = planets_[planet].queue[queue];
    for (size_t i = qv.size(); i-- > 0;) {
        const BuildEntry& e = qv[i];
        const TypeInfo& t = rules_->types[e.type];
        const int32_t required = queue == kGroundQueue ? t.required_ground_base : t.required_star_base;
        if (required <= level && valid_player(e.player) && prerequisites_met(e.player, planet, t, false)) continue;
        emit_cancel(planet, queue, e, false, false);  // re-evaluation (0x402490 / 0x402660): silent
        qv.erase(qv.begin() + static_cast<std::ptrdiff_t>(i));  // no refund [M]
        if (i == 0) {
            if (!qv.empty()) restart_head(qv[0]);
            break;  // deleting the head stops the walk [H]
        }
    }
}

void GalacticSim::pop_head(PlanetIndex planet, uint32_t queue) {
    auto& qv = planets_[planet].queue[queue];
    qv.erase(qv.begin());
    if (!qv.empty()) restart_head(qv[0]);
}

bool GalacticSim::enemy_fleet_in_orbit(PlanetIndex planet, int32_t player) const {
    for (uint32_t f : planets_[planet].orbit) {
        const FleetState& fl = fleets_[f];
        if (!fl.alive || !hostile(fl.owner, player)) continue;  // visibility not modelled: all visible
        for (ObjectHandle m : fl.contents)
            if (store_->alive(m) && rules_->types[store_->type(m)].ai_combat_power > 0.0f) return true;
    }
    return false;
}

bool GalacticSim::starbase_orbit_blocked(PlanetIndex planet, int32_t player) const {
    for (const uint32_t f : planets_[planet].orbit)
        if (fleets_[f].alive && fleets_[f].owner != player && fleets_[f].counts_for_starbase && !hidden(fleets_[f].object))
            return true;
    return false;
}

bool GalacticSim::contested_surface(PlanetIndex planet) const {
    // GE 2.5 step 3 presence checks 0x3f9270 / 0x3f9220 [L]: two different players on the surface.
    int32_t first = kNoPlayer;
    for (ObjectHandle u : planets_[planet].surface) {
        if (!store_->alive(u)) continue;
        if (first == kNoPlayer) first = store_->owner(u);
        else if (store_->owner(u) != first) return true;
    }
    return false;
}

void GalacticSim::service_production(PlanetIndex planet) {
    PlanetState& p = planets_[planet];
    const int32_t now = frame_;
    for (uint32_t q = 0; q < 2; ++q) {
        auto& qv = p.queue[q];
        if (qv.empty()) continue;
        BuildEntry& e = qv[0];
        const TypeInfo& t = rules_->types[e.type];
        // 1. starbase upgrade head without an owned starbase: dropped, no refund, the service returns [H/M].
        if (t.kind == UnitKind::StarBase && t.base_level > 1 && p.starbase_owner != e.player) {
            emit_cancel(planet, q, e, false, false);  // the service drops the head: silent
            pop_head(planet, q);
            return;
        }
        // 2. starbase in production with a fleet of another player in orbit (planet not in battle) [H]
        //    (docs/re/STARBASE_ORBIT_FLEETS.md: no ally exemption, no combat-power test).
        if (is_star_base_type(t) && !p.in_battle && starbase_orbit_blocked(planet, e.player)) {  // DUMMY_STAR_BASE 0x5C
            emit_cancel(planet, q, e, false, false);  // the service drops the head: silent
            pop_head(planet, q);
            return;
        }
        const bool payg = pays_as_you_go(e.player);
        const float rem = econ::timer_remaining_seconds(e.start, e.duration, now);
        // Head done 0x498f70 [H]: a pay-as-you-go head is done when the remaining time cached by the previous service
        // (+0x1c, written when an installment is paid) is 0, so it finishes one service after its timer runs out (#1392);
        // an up-front payer when its timer is due.
        const bool done = payg ? e.remaining == 0.0f : econ::timer_due(e.start, e.duration, now);
        if (done) {
            // Ground cap stall [L]: the head waits.
            if (q == kGroundQueue && static_cast<int32_t>(p.surface.size()) >= rules_->constants.max_ground_forces_on_planet &&
                contested_surface(planet))
                continue;
            const BuildEntry finished = e;
            pop_head(planet, q);  // pop, then create; the next entry's timer starts now
            complete_build(planet, finished);
            continue;
        }
        if (!payg) {
            e.remaining = rem;  // countdown advances (speech at 60 s / 10 s is UI)
            continue;
        }
        // Pay as you go: installment for the time that passed [H]. An AI player pays through its AI budget (0x53b900,
        // q2f t01 [H]: the hook decides how much, the credits floor at 0); anyone else needs credits >= a.
        const float a = econ::payg_installment(e.remaining, rem, e.build_time, e.cost);
        const PlayerState& owner = players_[static_cast<size_t>(e.player)];
        float pay = -1.0f;
        if (hooks_.installment && owner.ai && !owner.human)
            pay = hooks_.installment(planet, q, e, a);
        else if (owner.account.credits >= a)
            pay = a;
        if (pay >= 0.0f) {
            add_credits(e.player, -pay, false);
            e.remaining = rem;
        } else {
            e.start = now;  // re-armed from now with the cached remaining time: paused (0x499090)
            e.duration = econ::timer_frames(e.remaining);
        }
    }
}

// ProductionBehavior::Service (AI_GALACTIC_3 §5): the AI market of the planet (A2 galactic hook), then its queues.
void GalacticSim::planet_production(PlanetIndex planet) {
    if (hooks_.production) hooks_.production(planet);
    if (valid_planet(planet)) service_production(planet);
}

void GalacticSim::complete_build(PlanetIndex planet, const BuildEntry& e) {
    const TypeInfo& t = rules_->types[e.type];
    const uint32_t q = static_cast<uint32_t>(std::max(queue_kind_of(t), 0));
    count_build(e.player, e.type);  // OI galactic: 0x2821b0, the lifetime build count (SG 1.3 step 22)
    if (t.advances_tech != 0) {  // tech upgrade (0x288980)
        // REMAINING_GAPS 2: the level becomes the item's value (clamped to the max tech), with the unlock sweep.
        emit_production(GalacticEventKind::ProductionCompleted, planet, q, e, 0);
        set_tech_level(e.player, t.advances_tech, true);
        return;
    }
    last_spawn_ = {};
    const ObjectHandle old_base = t.kind == UnitKind::StarBase ? planets_[planet].starbase : ObjectHandle{};
    const int32_t old_base_type = store_->alive(old_base) ? static_cast<int32_t>(store_->type(old_base)) : -1;  // storyb t14
    const bool created = create_unit(e.player, planet, e.type);
    const int32_t made = created && store_->exists(last_spawn_) ? static_cast<int32_t>(store_->id(last_spawn_)) : 0;
    emit_production(GalacticEventKind::ProductionCompleted, planet, q, e, made);
    if (created && t.kind == UnitKind::StarBase) {
        GalacticEvent ev;
        ev.kind = GalacticEventKind::StarbaseLevelChanged;
        ev.player = e.player;
        ev.planet = planet;
        ev.type = e.type;
        ev.value = planets_[planet].starbase_level;
        ev.other_player = old_base_type;
        emit(ev);
    }
    if (!created && t.kind != UnitKind::StarBase && t.kind != UnitKind::GroundStructure)
        add_credits(e.player, econ::refund_amount(pays_as_you_go(e.player), e.remaining, e.build_time, e.cost), true);
    // #191 (0x402840 [H]): the paid cost on the new object (+0x32c), read back by the sell refund: 0x499000, the same
    // amount as the failed-creation refund above (the full cost once done). [port] the score's read is not modelled
    // (tier 3: nothing reads it yet).
    if (created && store_->exists(last_spawn_))
        set_paid_cost(last_spawn_, econ::refund_amount(pays_as_you_go(e.player), e.remaining, e.build_time, e.cost));
}

float GalacticSim::paid_cost(ObjectHandle object) const {
    if (records_.paid_costs.empty() || !store_->exists(object)) return 0.0f;
    const int32_t id = static_cast<int32_t>(store_->id(object));
    const auto it = std::lower_bound(records_.paid_costs.begin(), records_.paid_costs.end(), id,
                                     [](const std::pair<int32_t, float>& e, int32_t k) { return e.first < k; });
    return it != records_.paid_costs.end() && it->first == id ? it->second : 0.0f;
}

void GalacticSim::set_paid_cost(ObjectHandle object, float credits) {
    if (!store_->exists(object)) return;
    const int32_t id = static_cast<int32_t>(store_->id(object));
    auto it = std::lower_bound(records_.paid_costs.begin(), records_.paid_costs.end(), id,
                               [](const std::pair<int32_t, float>& e, int32_t k) { return e.first < k; });
    const bool found = it != records_.paid_costs.end() && it->first == id;
    if (credits == 0.0f) {
        if (found) records_.paid_costs.erase(it);
    } else if (found) {
        it->second = credits;
    } else {
        records_.paid_costs.insert(it, {id, credits});
    }
}

// #191: GalacticSellEventClass::Execute 0x5327a0 [H] (docs/re/GALACTIC_SELL.md).
RejectReason GalacticSim::sell(int32_t player, ObjectHandle object) {
    if (!store_->alive(object)) return RejectReason::InvalidUnit;
    const float paid = paid_cost(object);
    const uint32_t t = static_cast<uint32_t>(store_->type(object));
    // [port] the type is the object's own (0x3973b0 derives it from behaviours 4 / 5 / 0x16 [M]; tier 1 for the
    // shipped structures, whose derived type is their own).
    const int32_t build_cost = t < rules_->types.size() ? rules_->types[t].build_cost : 0;
    int32_t refund = build_cost / 2;  // cdq / sar: halving toward zero
    // Retail removes the carried objects (TRANSPORT contents) and the attached ones (+0xC0), then the object, through
    // 0x391310 (not the death handler). [port] destroy_object: a fleet's members go with it; the port's galactic objects
    // carry and attach nothing else (a company is one object) (tier 1). Whether 0x391310 raises the score's destroyed
    // signal and ObjectDestroyed as destroy_object does was not traced [L] (tier 2: the end-of-game statistics).
    destroy_object(object);
    if (paid > 1.0f) {
        const float half = paid / 2.0f;  // 0x22f9c0: (int)(x + 0.5f), (int)(x - 0.5f) below 0, in float
        refund = static_cast<int32_t>(0.0f <= half ? half + 0.5f : half - 0.5f);
    }
    else if (paid > 0.0f) {
        refund = 0;
    }
    if (refund > 0 && valid_player(player)) add_credits(player, static_cast<float>(refund), false);  // Add_Credits(P, r, 0)
    return RejectReason::None;
}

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
        return true;
    }
    case UnitKind::GroundStructure:
        p.structures.push_back(spawn(player, planet, type, p.object));
        return true;
    case UnitKind::GroundUnit:
        // OI galactic (SG 1.7): a company with a Company_Transport_Unit is placed as a transport (surface or a new
        // orbit fleet); without one the former surface placement stays [port].
        if (t.company_transport < rules_->types.size()) return place_company(player, planet, type);
        p.surface.push_back(spawn(player, planet, type, {}));
        return true;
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
    if (const auto it = std::lower_bound(live_fleets_.begin(), live_fleets_.end(), fleet); it != live_fleets_.end() && *it == fleet)
        live_fleets_.erase(it);
    store_->destroy(f.object);
}

PlanetIndex GalacticSim::location_of(ObjectHandle object) const {
    const uint32_t fl = fleet_of(object);
    if (fl != kNoFleet) return fleets_[fl].planet;
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        const PlanetState& p = planets_[i];
        if (p.starbase == object || std::find(p.structures.begin(), p.structures.end(), object) != p.structures.end() ||
            std::find(p.surface.begin(), p.surface.end(), object) != p.surface.end())
            return i;
    }
    for (const FleetState& f : fleets_)
        if (f.alive && std::find(f.contents.begin(), f.contents.end(), object) != f.contents.end()) return f.planet;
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
            GalacticEvent ev;
            ev.kind = GalacticEventKind::StarbaseLevelChanged;
            ev.player = p.starbase_owner;
            ev.planet = pi;
            ev.value = 0;
            ev.other_player = store_->alive(object) ? static_cast<int32_t>(store_->type(object)) : -1;  // storyb t14
            emit(ev);
            p.starbase_owner = kNoPlayer;
        }
        erase_value(p.structures, object);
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

RejectReason GalacticSim::invade(int32_t player, PlanetIndex planet, std::span<const ObjectHandle> units) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (!valid_planet(planet)) return RejectReason::InvalidTarget;
    if (!surface_accessible(planet)) return RejectReason::NotAllowed;  // Invade 0x6ce600 / Land_Units 0x6cec80: 0x375220
    PlanetState& p = planets_[planet];
    bool defended = false;
    for (ObjectHandle s : p.structures)
        if (store_->alive(s) && hostile(store_->owner(s), player)) defended = true;
    for (ObjectHandle s : p.surface)
        if (store_->alive(s) && hostile(store_->owner(s), player)) defended = true;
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
    GalacticEvent ev;
    ev.kind = GalacticEventKind::UnitsLanded;
    ev.player = player;
    ev.planet = planet;
    ev.value = static_cast<int32_t>(landing.size());
    emit(ev);
    return RejectReason::None;
}

// ---- fleets -------------------------------------------------------------------------------------------------

RejectReason GalacticSim::move_fleet(int32_t player, uint32_t fleet, PlanetIndex destination) {
    if (!valid_player(player)) return RejectReason::InvalidPlayer;
    if (fleet >= fleets_.size() || !fleets_[fleet].alive) return RejectReason::InvalidUnit;
    FleetState& f = fleets_[fleet];
    if (f.owner != player) return RejectReason::NotOwner;
    if (f.moving || f.planet == kInvalidPlanet) return RejectReason::NotAllowed;  // GE 3.1 step 1 [H]
    if (!valid_planet(destination)) return RejectReason::InvalidTarget;
    if (story_.gates.has(destination, StoryGates::kRestricted)) return RejectReason::NotAllowed;  // SET_PLANET_RESTRICTED (STY1)
    // Player orders path with every request flag set (move mode 5) [M]: the event carries no mode.
    PathRequest req;
    req.source = f.planet;
    req.destination = destination;
    const PlayerView view = player_view(player, true);
    std::vector<PlanetIndex> path;
    if (!find_fleet_path(graph_, view, req, scratch_, path)) return RejectReason::InvalidTarget;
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
    for (size_t i = 1; i < p.size(); ++i)
        if (story_.gates.has(p[i], StoryGates::kRestricted)) return RejectReason::NotAllowed;  // SET_PLANET_RESTRICTED (STY1)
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
    if (emit_events_) {
        GalacticEvent ev;
        ev.kind = leave_orbit ? GalacticEventKind::FleetDeparted : GalacticEventKind::FleetBounced;
        ev.fleet = fleet;
        ev.object = static_cast<int32_t>(store_->id(f.object));
        ev.player = f.owner;
        ev.planet = from;
        ev.other_planet = to;
        emit(ev);
    }
    if (leave_orbit) {
        remove_from_orbit(from, fleet);
        f.planet = kInvalidPlanet;
        // The origin's production is re-evaluated with its current levels (0x4358c0) [H].
        reevaluate_queue(from, kGroundQueue, ground_base_level(from));
        reevaluate_queue(from, kSpaceQueue, planets_[from].starbase_level);
    }
    f.planet = kInvalidPlanet;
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

bool GalacticSim::orbit_conflict(PlanetIndex planet, int32_t mover) const {
    // Enter-orbit conflict test (0x4338d0) [M]: a hostile combat fleet in orbit or a hostile starbase.
    const PlanetState& p = planets_[planet];
    if (p.starbase_level > 0 && hostile(p.starbase_owner, mover)) return true;
    return enemy_fleet_in_orbit(planet, mover);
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
    // 1. inaccessible planet: turn back to the previous hop and stop there [H].
    if (p.hidden && (!players_[static_cast<size_t>(f.owner)].human || !p.in_battle)) {
        f.path = {at, prev};
        f.path_index = 1;
        depart_hop(fleet, at, prev, false);
        return;
    }
    // 2. enter orbit.
    f.planet = at;
    p.orbit.push_back(fleet);
    const bool conflict = orbit_conflict(at, f.owner);
    const bool intermediate = f.path_index + 1 < f.path.size();
    const bool pass = intermediate && (!conflict || benefits(f.owner));
    if (emit_events_) {
        GalacticEvent ev;
        ev.kind = GalacticEventKind::FleetArrived;
        ev.fleet = fleet;
        ev.object = static_cast<int32_t>(store_->id(f.object));
        ev.player = f.owner;
        ev.planet = at;
        ev.other_planet = prev;
        ev.value = pass ? kArrivePassThrough : intermediate ? kArriveIntercepted : kArriveFinal;
        emit(ev);
    }
    // 3. intermediate hop: continue unless intercepted; Underworld (benefits from corruption) runs through [H].
    if (pass) {
        ++f.path_index;
        depart_hop(fleet, at, f.path[f.path_index], true);
        return;
    }
    // 4. final hop or stopped (0x56a1e0, A2K_T08_RE_ANSWERS Q1.3) [H]: speed 0, path cleared; the fleet takes a slot of
    // its own and merges only for a requested slot.
    f.hop_speed = 0.0f;
    f.path.clear();
    f.path_index = 0;
    const int32_t mover = f.owner;
    // The request (fleet data +0x90, written only by FleetManagement op 8 = the galaxy-map GUI drop, Playtest 3 t07) is
    // read and reset at every final arrival. AI fleets never request one.
    const int32_t want = f.want_planet == at ? f.want_slot : -1;
    f.want_planet = kInvalidPlanet;
    f.want_slot = -1;
    if (conflict && hooks_.conflicts) hooks_.conflicts->on_space_conflict(at, mover);  // S10: Initiate_Space_Conflict
    // Merge partner (no conflict, requested slot 1 or 2 only): the first fleet in orbit order holding that slot (0x3f9370,
    // any owner); merged (0x433dd0) only when it has the same owner. A requested slot 0 is a notification only, and no
    // request or a conflict never merges.
    uint32_t into = kNoFleet;
    if (!conflict && (want == 1 || want == 2)) {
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
    FleetState& arrived = fleets_[fleet];
    if (!(want >= 0 && !conflict && place_in_slot(fleet, want))) {
        int32_t slot = 0;
        for (const int32_t s : {1, 2, 0})
            if (slot_occupant(at, mover, s, fleet) == kNoFleet) {
                slot = s;
                break;
            }
        arrived.slot = static_cast<int8_t>(slot);
    }
    settle_slots(at);
}

// ---- frame --------------------------------------------------------------------------------------------------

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
    std::vector<ObjectHandle> order(serviced.rbegin(), serviced.rend());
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

// ---- story / ability hooks ------------------------------------------------------------------------------------

void GalacticSim::set_corruption(PlanetIndex planet, int8_t type, int32_t corrupting_player) {
    if (!valid_planet(planet)) return;
    const int8_t old = planets_[planet].corruption;
    const int32_t old_player = planets_[planet].corrupting_player;
    cancel_corruption_transition(planet);  // GRC 4.3 planet reset / instant paths
    planets_[planet].corruption = type;
    planets_[planet].corrupting_player = type == kCorruptionNone ? kNoPlayer : corrupting_player;
    rebuild_corruption_pairs(planet);
    if (old != type) corruption_unlocks(planet, old, old_player);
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
    if (valid_planet(planet)) planets_[planet].black_market_influences = on;
}
void GalacticSim::set_destroyed(PlanetIndex planet, bool destroyed) {
    if (valid_planet(planet)) planets_[planet].destroyed = destroyed;
}
void GalacticSim::set_credit_halt(PlanetIndex planet, int32_t until_frame) {
    if (valid_planet(planet)) planets_[planet].halt_until = std::max(planets_[planet].halt_until, until_frame);
}
void GalacticSim::set_siphon(PlanetIndex planet, int32_t player, float fraction, int32_t until_frame) {
    if (!valid_planet(planet)) return;
    PlanetState& p = planets_[planet];
    p.clear_siphon();  // the hero type and object: set by Siphon_Credits_Ability after this call (galab)
    p.siphon_player = player;
    p.siphon_fraction = fraction;
    p.siphon_until = until_frame;
}
void GalacticSim::set_income_limits(PlanetIndex planet, bool has_min, float min_value, bool has_max, float max_value) {
    if (!valid_planet(planet)) return;
    PlanetState& p = planets_[planet];
    p.min_income_set = has_min;
    p.min_income = min_value;
    p.max_income_set = has_max;
    p.max_income = max_value;
}
void GalacticSim::add_income_entry(PlanetIndex planet, float value, int32_t expiry) {
    if (!valid_planet(planet)) return;
    IncomeEntry e;
    e.kind = kIncomeAbility;
    e.value = value;
    e.expiry = expiry;
    planets_[planet].income.push_back(e);
}
void GalacticSim::set_hidden(PlanetIndex planet, bool hidden) {
    if (valid_planet(planet)) planets_[planet].hidden = hidden;
}
void GalacticSim::set_tech_level(int32_t player, int32_t level, bool sweep) {
    if (!valid_player(player)) return;
    PlayerState& ps = players_[static_cast<size_t>(player)];
    const int32_t old = ps.tech_level;
    ps.tech_level = std::min(level < 1 ? 0 : level, ps.max_tech_level);
    if (old != ps.tech_level) {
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
    while (!qv.empty()) {
        emit_cancel(planet, queue, qv.back(), false, false);  // battle-end wipe: silent
        qv.pop_back();
    }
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

// ---- CRC ----------------------------------------------------------------------------------------------------

void GalacticSim::hash_state(StateHasher& h) const {
    h.i32(frame_);
    h.i32(pause_);
    h.i32(last_cycle_frame_);
    h.i32(next_cycle_frame_);
    h.i32(cycle_counter_);
    // the records' CRC fields from the save's field lists (galactic_records.hpp), in the CRC's historical order.
    records::Hasher rec(h, *store_, &fleets_);
    h.u32(static_cast<uint32_t>(players_.size()));
    for (const PlayerState& p : players_) records::visit(rec, p);
    h.u32(static_cast<uint32_t>(planets_.size()));
    for (const PlanetState& p : planets_) records::visit(rec, p);  // a scenery row: its is_planet byte only
    uint32_t live = 0;
    for (const FleetState& f : fleets_) live += f.alive ? 1u : 0u;
    h.u32(live);
    for (const FleetState& f : fleets_)
        if (f.alive) records::visit(rec, f);
    if (!records_.paid_costs.empty()) {  // #191: hashed only once an object has a paid cost
        h.u32(0x50444331u);  // "PDC1"
        h.u32(static_cast<uint32_t>(records_.paid_costs.size()));
        for (const auto& [id, credits] : records_.paid_costs) {
            h.i32(id);
            h.f32(credits);
        }
    }
    if (!records_.company_survivors.empty()) {  // hashed only once a company lost members
        h.u32(0x43535631u);  // "CSV1"
        h.u32(static_cast<uint32_t>(records_.company_survivors.size()));
        for (const auto& [id, members] : records_.company_survivors) {
            h.i32(id);
            h.u32(static_cast<uint32_t>(members.size()));
            for (const uint32_t m : members) h.u32(m);
        }
    }
    {  // #68: the per-planet tactical upgrade lists, hashed only once a player has an entry
        bool any = false;
        for (const PlayerState& p : players_) any = any || !p.planet_upgrades.empty();
        if (any) {
            h.u32(0x50545531u);  // "PTU1"
            for (const PlayerState& p : players_) {
                h.u32(static_cast<uint32_t>(p.planet_upgrades.size()));
                for (const auto& [planet, t] : p.planet_upgrades) {
                    h.u32(planet);
                    h.u32(t);
                }
            }
        }
    }
    for (size_t pl = 0; pl < planets_.size(); ++pl) {  // #459: only planets with upgrade records (none: no bytes)
        const std::vector<PersistedUpgradeObject>& v = planets_[pl].upgrade_objects;
        if (v.empty()) continue;
        h.u32(0x55504731u);  // "UPG1"
        h.u32(static_cast<uint32_t>(pl));
        h.u32(static_cast<uint32_t>(v.size()));
        for (const PersistedUpgradeObject& r : v) {
            h.u32(r.type);
            h.i32(r.owner);
            h.i32(r.frame);
        }
    }
    if (!special_state_default()) hash_special(h);  // P4 sim (order: special_systems.hpp "CRC")
    if (!diplomacy_state_default()) hash_diplomacy(h);  // relation table + unlocked lists, once touched
    if (!slot_state_default()) hash_slots(h);  // Playtest 3 t07: orbit slots once a command chose one
    if (!oi_state_default()) hash_oi(h);  // OI galactic: stealth bytes, victory claims, max tech, build counts
    if (!reveal_state_default()) hash_reveal(h);  // GRC: local player, auto-reveal, revealed bytes, transitions
    if (!visibility_state_default()) hash_visibility(h);  // GRC 2: stored visibility modifier entries
    if (!galab_state_default()) hash_galab(h);  // galab: planet bonus holders, siphon sources, neutralized counts
    // structure marker memory of live objects only (the save keeps only those, so a loaded session hashes alike)
    uint32_t live_slots = 0;
    for (const StructureSlot& e : records_.structure_slots) live_slots += store_->alive(store_->find(e.object)) ? 1u : 0u;
    if (live_slots != 0) {
        h.u32(0x314C534Du);  // section marker "MSL1"
        h.u32(live_slots);
        for (const StructureSlot& e : records_.structure_slots) {
            if (!store_->alive(store_->find(e.object))) continue;
            h.i32(e.object);
            h.i32(e.slot);
            h.i32(e.marker);
        }
    }
    // #515 fleet-lead flags of live objects only (as the save), absent until a lead is set
    uint32_t live_leads = 0;
    for (const int32_t id : records_.pathfinders) live_leads += store_->alive(store_->find(static_cast<objects::ObjectId>(id))) ? 1u : 0u;
    if (live_leads != 0) {
        h.u32(0x314C4650u);  // section marker "PFL1"
        h.u32(live_leads);
        for (const int32_t id : records_.pathfinders)
            if (store_->alive(store_->find(static_cast<objects::ObjectId>(id)))) h.i32(id);
    }
}

void GalacticSim::register_crc(CrcRegistry& registry, const std::string& prefix, bool include_store) const {
    registry.add(prefix + ".state", [this](StateHasher& h) { hash_state(h); });
    if (include_store) store_->register_crc(registry, prefix + ".objects");
}

}  // namespace alamo::galactic
