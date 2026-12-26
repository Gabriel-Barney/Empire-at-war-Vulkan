#include "alamo/galactic/campaign.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

namespace alamo::galactic {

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

void GalacticSim::QueryMemo::clear() {
    production.clear();
    auto_spy.clear();
    std::fill(local_ready.begin(), local_ready.end(), uint8_t{0});
    player_bonus.clear();
    build_time_key = ~uint64_t{0};
    live_counts.clear();
    queued_counts.clear();
    std::fill(planet_structures_ready.begin(), planet_structures_ready.end(), uint8_t{0});
    std::fill(ground_base_levels.begin(), ground_base_levels.end(), int8_t{-1});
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
    ++reveal_.meta_gen;
    invalidate_query_memo();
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
    ++reveal_.meta_gen;
    invalidate_query_memo();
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
        ++reveal_.meta_gen;
        if (i == 0) {
            if (!qv.empty()) restart_head(qv[0]);
            break;  // deleting the head stops the walk [H]
        }
    }
}

void GalacticSim::pop_head(PlanetIndex planet, uint32_t queue) {
    auto& qv = planets_[planet].queue[queue];
    qv.erase(qv.begin());
    ++reveal_.meta_gen;
    invalidate_query_memo();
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

int32_t GalacticSim::sell_refund(ObjectHandle object) const {
    const float paid = paid_cost(object);
    if (paid > 1.0f) return static_cast<int32_t>(paid / 2.0f + 0.5f);  // 0x22f9c0: (int)(x + 0.5f), in float
    if (paid > 0.0f) return 0;
    // [port] the type is the object's own (0x3973b0 derives it from behaviours 4 / 5 / 0x16 [M]; tier 1 for the
    // shipped structures, whose derived type is their own).
    const uint32_t t = static_cast<uint32_t>(store_->type(object));
    return t < rules_->types.size() ? rules_->types[t].build_cost / 2 : 0;  // cdq / sar: halving toward zero
}

std::optional<GalacticSim::SellOffer> GalacticSim::sell_offer(int32_t player, ObjectHandle object, PlanetIndex planet) const {
    if (!store_->alive(object) || store_->owner(object) != player) return std::nullopt;
    const auto type = static_cast<uint32_t>(store_->type(object));
    if (type >= rules_->types.size()) return std::nullopt;
    using Sellable = TypeSpecial::Sellable;
    const auto sellable = [this](uint32_t i) { return rules_->special.type(i).sellable; };
    const auto kept = [&](uint32_t i) {
        return sellable(i) == Sellable::Never || (sellable(i) == Sellable::Default && rules_->types[i].named_hero);
    };
    const TypeInfo& t = rules_->types[type];
    if (kept(type) || (t.super && sellable(type) == Sellable::Default)) return std::nullopt;
    for (const uint32_t m : company_members(object))
        if (m < rules_->types.size() && kept(m)) return std::nullopt;
    SellOffer offer{sell_refund(object)};
    if (valid_planet(planet) && (is_ground_structure_type(t) || is_orbital_structure_type(t)))  // 0x401a20
        for (const auto& q : planets_[planet].queue)
            for (const BuildEntry& e : q)
                for (const auto& any_of : rules_->types[e.type].required_special_groups)
                    offer.in_production = offer.in_production || std::find(any_of.begin(), any_of.end(), type) != any_of.end();
    return offer;
}

// #191: GalacticSellEventClass::Execute 0x5327a0 [H] (docs/re/GALACTIC_SELL.md).
RejectReason GalacticSim::sell(int32_t player, ObjectHandle object) {
    if (!store_->alive(object)) return RejectReason::InvalidUnit;
    const int32_t refund = sell_refund(object);
    // Retail removes the carried objects (TRANSPORT contents) and the attached ones (+0xC0), then the object, through
    // 0x391310 (not the death handler). [port] destroy_object: a fleet's members go with it; the port's galactic objects
    // carry and attach nothing else (a company is one object) (tier 1). Whether 0x391310 raises the score's destroyed
    // signal and ObjectDestroyed as destroy_object does was not traced [L] (tier 2: the end-of-game statistics).
    destroy_object(object);
    if (refund > 0 && valid_player(player)) add_credits(player, static_cast<float>(refund), false);  // Add_Credits(P, r, 0)
    return RejectReason::None;
}

}  // namespace alamo::galactic
