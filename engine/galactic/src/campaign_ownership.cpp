#include "alamo/galactic/campaign.hpp"

#include <algorithm>
#include <utility>

namespace alamo::galactic {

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
        if (is_live_ground_structure(s)) return store_->owner(s);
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
        ++reveal_.meta_gen;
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
    if (p.control != before) ++reveal_.meta_gen;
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
    ++reveal_.meta_gen;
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

}  // namespace alamo::galactic
