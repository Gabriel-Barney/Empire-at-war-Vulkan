#include "galactic_ai_tokens_impl.hpp"

namespace alamo::ai {

// ================================================================ S2 snapshot

GalacticSnapshot snapshot_from_sim(const gal::GalacticSim& sim, bool ai_uses_fog_galactic) {
    // only const queries below: one auto-spy holder scan per player for every planet's visibility mask
    const gal::GalacticSim::QueryScan scan(sim);
    GalacticSnapshot s;
    const auto planets = sim.planets();
    const auto players = sim.players();
    const auto& rules = sim.rules();
    const objects::ObjectStore& st = sim.store();
    s.planet_count = static_cast<uint32_t>(planets.size());
    for (size_t p = 0; p < players.size(); ++p) {
        PerceptionPlayer pp;
        const uint32_t f = players[p].faction;
        pp.neutral = f < rules.factions.size() && rules.factions[f].is_neutral;
        pp.benefits_from_corruption = f < rules.factions.size() && rules.factions[f].benefits_from_corruption;
        pp.is_human = players[p].human;
        pp.has_ai_system = players[p].ai;
        s.players.push_back(pp);
    }
    const size_t P = players.size();
    s.relation.assign(P * P, 1);
    for (size_t a = 0; a < P; ++a)
        for (size_t b = 0; b < P; ++b) {
            if (a == b) {
                s.relation[a * P + b] = 0;
                continue;
            }
            // 0x4ad9f0 table (A2F_RE_READS §3.2 [H]): 0 friendly (self, ally), 1 enemy, 2 neutral. The port enum is Self 0,
            // Ally 1, Neutral 2, Enemy 3, so the map is explicit.
            switch (sim.relation(static_cast<int32_t>(a), static_cast<int32_t>(b))) {
                case gal::Relation::Self:
                case gal::Relation::Ally: s.relation[a * P + b] = 0; break;
                case gal::Relation::Enemy: s.relation[a * P + b] = 1; break;
                case gal::Relation::Neutral: s.relation[a * P + b] = 2; break;
            }
        }
    auto power = [&](ObjectHandle h) {
        const objects::TypeIndex t = st.type(h);
        return t < rules.types.size() ? rules.types[t].ai_combat_power : 0.0f;
    };
    s.unit_begin.push_back(0);
    s.structure_begin.push_back(0);
    for (size_t i = 0; i < planets.size(); ++i) {
        const gal::PlanetState& ps = planets[i];
        s.owner.push_back(ps.owner);
        s.political_control.push_back(ps.control);
        s.starbase_level.push_back(ps.starbase_level);
        s.starbase_power.push_back(ps.starbase && st.alive(ps.starbase) ? power(ps.starbase) : 0.0f);
        s.corruption.push_back(ps.corruption);
        for (const uint32_t f : ps.orbit) {
            if (f >= sim.fleets().size() || !sim.fleets()[f].alive) continue;
            for (const ObjectHandle u : sim.fleets()[f].contents) {
                if (!st.alive(u)) continue;
                const objects::TypeIndex t = st.type(u);
                const bool space = t < rules.types.size() && space_kind(rules.types[t].kind);
                s.units.push_back({st.owner(u), power(u), space ? UnitLayer::Space : UnitLayer::Ground});
            }
        }
        for (const ObjectHandle u : ps.surface)
            if (st.alive(u)) s.units.push_back({st.owner(u), power(u), UnitLayer::Ground});
        s.unit_begin.push_back(static_cast<uint32_t>(s.units.size()));
        for (const ObjectHandle u : ps.structures)
            if (st.alive(u)) s.structure_power.push_back(power(u));
        s.structure_begin.push_back(static_cast<uint32_t>(s.structure_power.size()));
    }
    // AIUsesFogOfWarGalactic (GC +0x2EC; shipped False => the AI sees live values, AI_GALACTIC_TOKENS fog answer).
    s.fog_disabled = !ai_uses_fog_galactic;
    // GRC 2 visibility (GALACTIC_REVEAL_CORRUPTION §2.3): the fogged leaves of an AI player follow the presence level
    // the sim signals with 0xE for that player (0xFFFFFFFF when it owns the planet); spies and story entries do not enter
    // the signal [M: the signal carries the presence value only]. Only read while fog is on, so only built then.
    if (ai_uses_fog_galactic) {
        s.visibility.assign(players.size(), {});
        for (size_t p = 0; p < players.size(); ++p) {
            if (!players[p].ai) continue;
            std::vector<uint32_t>& row = s.visibility[p];
            row.resize(planets.size());
            for (size_t i = 0; i < planets.size(); ++i)
                row[i] = sim.visibility_sources(static_cast<PlanetIndex>(i), static_cast<int32_t>(p)).presence;
        }
    }
    // The LOCAL player's folded mask (PD +0x1A8) bits the non-AI branches read: 0x1 ownership visible (passability),
    // 0x10 orbiting units visible (danger). No local player (all AI): left empty = visible.
    if (const int32_t local = sim.local_player(); local >= 0) {
        s.ownership_visible = galactic::Bitset(planets.size());
        s.local_orbit_visible = galactic::Bitset(planets.size());
        for (size_t i = 0; i < planets.size(); ++i) {
            const uint32_t m = sim.visibility_mask(static_cast<PlanetIndex>(i), local);
            s.ownership_visible.set(i, (m & gal::kVisPlanetOwnership) != 0);
            s.local_orbit_visible.set(i, (m & gal::kVisFleetPresence) != 0);
        }
    }
    // LOCAL reveal state (GALACTIC_REVEAL_CORRUPTION 1.1): Is_Planet_Revealed takes no player, so the AI reads the
    // local human's bytes. Multiplayer is not modelled by the sim.
    s.planet_auto_reveal = sim.planet_auto_reveal();
    s.revealed = galactic::Bitset(planets.size());
    s.hidden = galactic::Bitset(planets.size());
    for (size_t i = 0; i < planets.size(); ++i) {
        s.revealed.set(i, sim.planet_revealed_raw(static_cast<PlanetIndex>(i)));
        s.hidden.set(i, !planets[i].is_planet || planets[i].hidden);  // no data pack / hidden byte +0x2E0
    }
    return s;
}

// ---------------------------------------------------------------- player conflict stamps (§8.2)

void GalacticSimTokenResolver::stamp_players(bool space, int32_t attacker, int32_t defender, int32_t now) {
    // Listener 0x66d490 [H]: the evaluator's player id == the record's defender -> defender stamp; else == the attacker ->
    // attacker stamp. Every player has its own evaluator, so each player of the record gets its own role's stamp.
    std::vector<int32_t>& def = player_stamps_[space ? 0u : 2u];
    std::vector<int32_t>& att = player_stamps_[space ? 1u : 3u];
    const size_t n = sim_->players().size();
    if (def.size() < n) def.resize(n, -1);
    if (att.size() < n) att.resize(n, -1);
    for (size_t p = 0; p < n; ++p) {
        const auto id = static_cast<int32_t>(p);
        if (id == defender) def[p] = now;
        else if (id == attacker) att[p] = now;
    }
}

int32_t GalacticSimTokenResolver::player_stamp(int which, int32_t player) const {
    if (which < 0 || which > 3 || player < 0) return -1;
    const std::vector<int32_t>& s = player_stamps_[static_cast<size_t>(which)];
    return static_cast<size_t>(player) < s.size() ? s[static_cast<size_t>(player)] : -1;
}

void GalacticSimTokenResolver::observe_conflicts(const gal::ConflictManager& cm, int32_t now) {
    ++epoch_;  // CachedProbe: entries may change here
    const std::vector<gal::ConflictLogEntry>& log = cm.log();
    // A version-1 image (no observer state) or a log shorter than the position seen: re-synchronise without stamping.
    if (conflict_log_seen_ == kLogUnseen || conflict_log_seen_ > log.size()) conflict_log_seen_ = static_cast<uint32_t>(log.size());
    const auto same = [](const ObservedConflict& a, uint8_t kind, uint32_t planet, int32_t att, int32_t def) {
        return a.valid && a.kind == kind && a.planet == planet && a.attacker == att && a.defender == def;
    };
    constexpr auto kSpace = static_cast<uint8_t>(gal::ConflictKind::Space);
    constexpr auto kLand = static_cast<uint8_t>(gal::ConflictKind::Land);
    // q6 t18 (AI_GALACTIC_TOKENS §9.9 items 2-3): the conflict services' own 0xE signals to the record's attacker when it has
    // an AI system: space state 4 -> mask 0x70, land state -1 -> mask 0x180 [M: a land head's state -1 also runs for a drop].
    const auto conflict_signal = [this](bool space, uint32_t planet, int32_t attacker) {
        const auto players = sim_->players();
        if (attacker < 0 || static_cast<size_t>(attacker) >= players.size() || !players[static_cast<size_t>(attacker)].ai) return;
        visibility_event(static_cast<PlanetIndex>(planet), attacker, space ? 0x70u : 0x180u);
    };
    // 1. Records that left the queues since the last pass (log order).
    bool space_logged = false;
    for (size_t i = conflict_log_seen_; i < log.size(); ++i) {
        const gal::ConflictLogEntry& e = log[i];
        const auto kind = static_cast<uint8_t>(e.kind);
        // the planet's TimeSinceSpaceConflict / TimeSinceGroundConflict stamp, at the end of a battle that was
        // resolved or fought ([M] a dropped record is no battle end).
        if (e.how != 0 && e.planet != kInvalidPlanet) {
            std::vector<int32_t>& ps = e.kind == gal::ConflictKind::Space ? stamp_space_ : stamp_ground_;
            if (static_cast<size_t>(e.planet) < ps.size()) ps[static_cast<size_t>(e.planet)] = frame_;  // the clock of refresh()
        }
        const bool matched = same(active_, kind, e.planet, e.attacker, e.defender);
        const ObservedConflict seen = matched ? active_ : ObservedConflict{};
        if (matched) active_ = {};
        if (kind == kSpace) {
            space_logged = true;
            // a drop raises 0x11 itself (validation failure, before the head goes); any other end stamps only a record
            // whose start was not observed (started and ended inside one service), never a story-linked battle
            if (e.how == 0 || !(matched && (seen.space_stamped || seen.linked))) stamp_players(true, e.attacker, e.defender, now);
            if (e.how != 0 && !matched) conflict_signal(true, e.planet, e.attacker);  // passed state 4 inside one service
        } else {
            if (e.how == 1 && !(matched && (seen.ground_stamped || seen.in_battle)))
                stamp_players(false, e.attacker, e.defender, now);  // a land auto-resolve that began and ended inside one service
            if (!matched) conflict_signal(false, e.planet, e.attacker);  // its state -1 ran inside one service
        }
    }
    conflict_log_seen_ = static_cast<uint32_t>(log.size());
    // 2. The active conflict now.
    const gal::ConflictState st = cm.state();
    if (st == gal::ConflictState::Idle) {
        active_ = {};
        return;
    }
    ObservedConflict cur;
    cur.valid = true;
    if (st == gal::ConflictState::InBattle) {
        const gal::BattleRequest& rq = cm.active_request();
        cur.kind = static_cast<uint8_t>(rq.info.kind);
        cur.planet = rq.info.planet;
        cur.attacker = rq.info.attacker;
        cur.defender = rq.info.defender;
        cur.linked = rq.linked;
    } else {
        // [port] the manager does not expose its active kind: a conflict seen before keeps its kind; a new one is the
        // space head (the service runs it first) unless a space record ended in this pass or no space record is queued.
        const uint8_t kind = active_.valid ? active_.kind : (!space_logged && !cm.space_queue().empty() ? kSpace : kLand);
        const std::vector<gal::ConflictInfo>& q = kind == kSpace ? cm.space_queue() : cm.land_queue();
        if (q.empty()) {
            active_ = {};
            return;
        }
        cur.kind = kind;
        cur.planet = q.front().planet;
        cur.attacker = q.front().attacker;
        cur.defender = q.front().defender;
    }
    if (!same(active_, cur.kind, cur.planet, cur.attacker, cur.defender)) {
        active_ = cur;  // a new active conflict: state -1 -> 4 happened in this service (a linked battle bypasses it)
        if (cur.kind == kSpace && !cur.linked) {
            stamp_players(true, cur.attacker, cur.defender, now);
            active_.space_stamped = true;
        }
        if (!cur.linked) conflict_signal(cur.kind == kSpace, cur.planet, cur.attacker);
    }
    if (active_.kind == kLand) {
        if (st == gal::ConflictState::InBattle) {
            active_.in_battle = true;
        } else if ((st == gal::ConflictState::AutoSetup || st == gal::ConflictState::AutoRunning) && !active_.ground_stamped &&
                   !active_.in_battle) {
            stamp_players(false, active_.attacker, active_.defender, now);  // vf3: the land auto-resolve began
            active_.ground_stamped = true;
        }
    }
}

}  // namespace alamo::ai
